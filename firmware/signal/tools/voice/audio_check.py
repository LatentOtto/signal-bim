"""Laptop-side check of the Mosaico UDP audio link (no Agora needed).

1. Records the Mosaico mic (UDP :5005) for N seconds -> mic_check.wav, prints levels.
2. Sends a 440 Hz tone, then the recording, to the Mosaico speaker (UDP :5006).

Wire format: 16 kHz mono s16le, 640-byte (20 ms) datagrams.
Usage: python audio_check.py [seconds]
"""
import array
import math
import socket
import sys
import time
import wave

RATE = 16000
FRAME_BYTES = 640
MIC_PORT = 5005
DEVICE_PORT = 5006


def rms(pcm: bytes) -> float:
    a = array.array("h", pcm)
    return math.sqrt(sum(x * x for x in a) / len(a)) if a else 0.0


def send_paced(sock, addr, pcm: bytes) -> None:
    t0 = time.perf_counter()
    for i in range(0, len(pcm) - FRAME_BYTES + 1, FRAME_BYTES):
        sock.sendto(pcm[i:i + FRAME_BYTES], addr)
        delay = t0 + (i // FRAME_BYTES + 1) * 0.02 - time.perf_counter()
        if delay > 0:
            time.sleep(delay)


def main() -> None:
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 5.0
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("0.0.0.0", MIC_PORT))
    sock.settimeout(5.0)
    print(f"Waiting for Mosaico mic audio on UDP {MIC_PORT}... speak near the device")
    frames, device = [], None
    deadline = None
    while deadline is None or time.time() < deadline:
        try:
            data, addr = sock.recvfrom(2048)
        except socket.timeout:
            print("No audio received in 5 s (check firewall UDP 5005 and LAPTOP_IP).")
            return
        if deadline is None:
            device = (addr[0], DEVICE_PORT)
            deadline = time.time() + seconds
            print(f"Receiving from {addr[0]}")
        frames.append(data)
    pcm = b"".join(frames)
    with wave.open("mic_check.wav", "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(pcm)
    per_sec = [rms(pcm[i:i + RATE * 2]) for i in range(0, len(pcm), RATE * 2)]
    print(f"Got {len(frames)} frames ({len(pcm) / (RATE * 2):.1f} s, expected {seconds:.1f} s)")
    print("RMS per second:", " ".join(f"{v:.0f}" for v in per_sec), "(silence < ~100, speech > ~500)")
    print("Saved mic_check.wav")

    tone = array.array("h", (int(8000 * math.sin(2 * math.pi * 440 * n / RATE))
                             for n in range(RATE))).tobytes()
    print(f"Playing 1 s tone on the Mosaico speaker ({device[0]}:{DEVICE_PORT})...")
    send_paced(sock, device, tone)
    time.sleep(0.5)
    print("Playing your recording back on the Mosaico speaker...")
    send_paced(sock, device, pcm)
    print("Done. You should have heard a beep, then your own voice.")


if __name__ == "__main__":
    main()
