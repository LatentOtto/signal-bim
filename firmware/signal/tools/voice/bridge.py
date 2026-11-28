"""Mosaico <-> Agora ConvoAI voice bridge (runs on the laptop).

Mosaico mic  --UDP:5005-->  bridge --WebSocket--> browser page --Agora RTC--> agent hears user
agent voice  --Agora RTC--> browser page --WebSocket--> bridge --UDP:5006--> Mosaico speaker
transcripts  --Agora RTM--> browser page --WebSocket--> bridge --POST /caption--> sign.py /latest
sign.py high result --POST /speak--> bridge --ConvoAI /speak--> agent says phrase

Relay only: agent audio reaches the Mosaico only inside a window opened by our
own /speak request; anything else is dropped and the agent is interrupted.

Run:  .venv\\Scripts\\python bridge.py      then open http://127.0.0.1:8765 in Chrome, click Start.
"""
import asyncio
import array
import json
import math
import os
import pathlib
import subprocess
import sys
import time

import aiohttp
from aiohttp import web

from agora_token import build_rtc_rtm_token

HERE = pathlib.Path(__file__).resolve().parent
ENV_FILE = pathlib.Path(os.environ.get("AGORA_ENV", r"C:\Users\ASUS\Downloads\.env"))
PIPELINE_ID = os.environ.get("AGORA_PIPELINE_ID", "your-agent-studio-pipeline-id")
CHANNEL = "signal-demo"
AGENT_UID, USER_UID = "1000", "1001"
HTTP_PORT, MIC_PORT, DEVICE_PORT = 8765, 5005, 5006
SIGN_URL = "http://127.0.0.1:8000"
CONVOAI = "https://api.agora.io/api/conversational-ai-agent/v2/projects/{app}"
FRAME_BYTES = 640
# Window covers Agora start-up latency (~1-2 s) plus speech at ~0.1 s per character.
SPEAK_BASE_S, SPEAK_PER_CHAR_S, SPEAK_MAX_S = 4.0, 0.1, 20.0
UNSOLICITED_RMS = 600          # agent audio louder than this outside a window => interrupt
INTERRUPT_COOLDOWN_S = 3.0
SAY_FALLBACK = HERE / "say_on_mosaico.py"


def load_env(path: pathlib.Path) -> dict:
    out = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if "=" in line and not line.lstrip().startswith("#"):
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip().strip('"').strip("'")
    return out


class Bridge:
    def __init__(self, app_id: str, cert: str):
        self.app_id, self.cert = app_id, cert
        self.device = None              # (ip, port) learned from mic packets
        self.ws_clients = set()
        self.udp = None
        self.http = None
        self.agent_id = None
        self.agent_token = None
        self.speak_until = 0.0
        self.window_start = 0.0      # real-time pacing of agent audio to the device
        self.window_frames = 0
        self.last_interrupt = 0.0
        self.stats = dict(mic_in=0, to_page=0, agent_in=0, to_device=0, dropped_unsolicited=0,
                          speaks=0, captions=0, interrupts=0)

    # ---- Agora REST -------------------------------------------------------
    def _headers(self):
        return {"Authorization": f'agora token="{self.agent_token}"',
                "Content-Type": "application/json"}

    async def start_agent(self) -> dict:
        if self.agent_id:
            await self.stop_agent()   # it may have idled out; always start fresh
        self.agent_token = build_rtc_rtm_token(self.app_id, self.cert, CHANNEL, AGENT_UID)
        body = {
            "name": f"signal-{int(time.time())}",
            "pipeline_id": PIPELINE_ID,
            "properties": {
                "channel": CHANNEL,
                "token": self.agent_token,
                "agent_rtc_uid": AGENT_UID,
                "remote_rtc_uids": [USER_UID],
                "enable_string_uid": False,
                "idle_timeout": 300,
                "advanced_features": {"enable_rtm": True},
                "parameters": {"data_channel": "rtm"},
            },
        }
        url = CONVOAI.format(app=self.app_id) + "/join"
        async with self.http.post(url, json=body, headers=self._headers()) as r:
            text = await r.text()
            print(f"[agent] join -> {r.status} {text[:300]}")
            if r.status != 200:
                return {"error": r.status, "detail": text[:500]}
            self.agent_id = json.loads(text).get("agent_id")
            return {"agent_id": self.agent_id}

    async def stop_agent(self):
        if not self.agent_id:
            return
        url = CONVOAI.format(app=self.app_id) + f"/agents/{self.agent_id}/leave"
        try:
            async with self.http.post(url, headers=self._headers()) as r:
                print(f"[agent] leave -> {r.status}")
        finally:
            self.agent_id = None

    async def interrupt(self):
        if not self.agent_id or time.time() - self.last_interrupt < INTERRUPT_COOLDOWN_S:
            return
        self.last_interrupt = time.time()
        self.stats["interrupts"] += 1
        url = CONVOAI.format(app=self.app_id) + f"/agents/{self.agent_id}/interrupt"
        async with self.http.post(url, json={}, headers=self._headers()) as r:
            print(f"[agent] unsolicited speech -> interrupt {r.status}")

    async def speak(self, text: str) -> dict:
        text = text.strip()[:500]
        if not text:
            return {"ok": False}
        self.stats["speaks"] += 1
        self.speak_until = time.time() + min(SPEAK_MAX_S, SPEAK_BASE_S + SPEAK_PER_CHAR_S * len(text))
        self.window_start, self.window_frames = time.time(), 0
        if self.agent_id:
            url = CONVOAI.format(app=self.app_id) + f"/agents/{self.agent_id}/speak"
            body = {"text": text, "priority": "INTERRUPT", "interruptable": False}
            async with self.http.post(url, json=body, headers=self._headers()) as r:
                detail = (await r.text())[:200]
                print(f"[agent] speak {text!r} -> {r.status} {detail}")
                if r.status == 200:
                    return {"ok": True, "via": "agora"}
        # Fallback: Windows voice streamed straight to the Mosaico speaker.
        if self.device:
            subprocess.Popen([sys.executable, str(SAY_FALLBACK), text, "--device", self.device[0]],
                             creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            print(f"[speak] fallback voice {text!r}")
            return {"ok": True, "via": "fallback"}
        return {"ok": False, "error": "no agent and no device yet"}

    async def caption(self, text: str, final: bool):
        self.stats["captions"] += 1
        try:
            async with self.http.post(SIGN_URL + "/caption", json={"text": text, "final": final}) as r:
                await r.read()
        except aiohttp.ClientError as e:
            print(f"[caption] sign.py unreachable: {e}")

    # ---- audio paths ------------------------------------------------------
    def on_mic(self, data: bytes, addr):
        self.device = (addr[0], DEVICE_PORT)
        self.stats["mic_in"] += 1
        for ws in list(self.ws_clients):
            if not ws.closed:
                asyncio.ensure_future(ws.send_bytes(data))
                self.stats["to_page"] += 1

    def on_agent_audio(self, data: bytes):
        self.stats["agent_in"] += 1
        if not self.device:
            return
        now = time.time()
        if now <= self.speak_until:
            # Never faster than real time (+0.5 s burst): duplicates would overflow the device.
            budget = (now - self.window_start) / 0.02 + 25
            for i in range(0, len(data) - FRAME_BYTES + 1, FRAME_BYTES):
                if self.window_frames >= budget:
                    self.stats["paced_drop"] = self.stats.get("paced_drop", 0) + 1
                    continue
                self.udp.sendto(data[i:i + FRAME_BYTES], self.device)
                self.window_frames += 1
                self.stats["to_device"] += 1
            return
        self.stats["dropped_unsolicited"] += 1
        a = array.array("h", data)
        if a and math.sqrt(sum(x * x for x in a) / len(a)) > UNSOLICITED_RMS:
            asyncio.ensure_future(self.interrupt())


class MicProtocol(asyncio.DatagramProtocol):
    def __init__(self, bridge: Bridge):
        self.bridge = bridge

    def datagram_received(self, data, addr):
        self.bridge.on_mic(data, addr)


def make_app(bridge: Bridge) -> web.Application:
    routes = web.RouteTableDef()

    @routes.get("/")
    async def index(_):
        return web.FileResponse(HERE / "index.html")

    @routes.get("/config")
    async def config(_):
        return web.json_response({
            "appId": bridge.app_id, "channel": CHANNEL, "uid": int(USER_UID),
            "token": build_rtc_rtm_token(bridge.app_id, bridge.cert, CHANNEL, USER_UID),
        })

    @routes.post("/start")
    async def start(_):
        return web.json_response(await bridge.start_agent())

    @routes.post("/stop")
    async def stop(_):
        await bridge.stop_agent()
        return web.json_response({"ok": True})

    @routes.post("/speak")
    async def speak(req):
        body = await req.json()
        return web.json_response(await bridge.speak(body.get("text", "")))

    @routes.get("/status")
    async def status(_):
        return web.json_response({"agent_id": bridge.agent_id, "device": bridge.device,
                                  "speaking": time.time() <= bridge.speak_until, **bridge.stats})

    @routes.get("/ws")
    async def ws_handler(req):
        ws = web.WebSocketResponse(max_msg_size=1 << 20)
        await ws.prepare(req)
        bridge.ws_clients.add(ws)
        print("[page] connected")
        try:
            async for msg in ws:
                if msg.type == aiohttp.WSMsgType.BINARY:
                    bridge.on_agent_audio(msg.data)
                elif msg.type == aiohttp.WSMsgType.TEXT:
                    m = json.loads(msg.data)
                    if m.get("type") == "caption":
                        await bridge.caption(m.get("text", ""), bool(m.get("final")))
                    elif m.get("type") == "log":
                        print(f"[page] {m.get('text')}")
        finally:
            bridge.ws_clients.discard(ws)
            print("[page] disconnected")
        return ws

    app = web.Application()
    app.add_routes(routes)
    return app


async def main():
    env = load_env(ENV_FILE)
    app_id = env.get("AGORA_APP_ID", "")
    cert = env.get("AGORA_APP_CERTIFICATE") or env.get("AGORA_APP_CERT", "")
    if len(app_id) != 32 or len(cert) != 32:
        raise SystemExit(f"AGORA_APP_ID / AGORA_APP_CERTIFICATE missing in {ENV_FILE}")
    bridge = Bridge(app_id, cert)
    bridge.http = aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=10))
    loop = asyncio.get_running_loop()
    bridge.udp, _ = await loop.create_datagram_endpoint(
        lambda: MicProtocol(bridge), local_addr=("0.0.0.0", MIC_PORT))
    runner = web.AppRunner(make_app(bridge))
    await runner.setup()
    await web.TCPSite(runner, "127.0.0.1", HTTP_PORT).start()
    print(f"Bridge ready: open http://127.0.0.1:{HTTP_PORT} in Chrome and click Start")
    print(f"Listening for Mosaico mic on UDP {MIC_PORT}; channel '{CHANNEL}', pipeline {PIPELINE_ID}")
    try:
        while True:
            await asyncio.sleep(10)
            print("[stats]", json.dumps(bridge.stats), "device", bridge.device, "agent", bridge.agent_id)
    finally:
        await bridge.stop_agent()
        await bridge.http.close()
        await runner.cleanup()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
