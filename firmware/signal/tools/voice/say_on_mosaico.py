"""Speak text through the Mosaico speaker (Windows built-in voice, no Agora).

Renders text with System.Speech to 16 kHz mono 16-bit WAV, then streams it as
640-byte (20 ms) UDP frames to the Mosaico app_audio downlink (port 5006).

Usage: python say_on_mosaico.py "I need help, please." [--device 10.196.86.223]
Device IP default: env MOSAICO_IP.
"""
import argparse
import os
import socket
import subprocess
import tempfile
import time
import wave

FRAME_BYTES = 640
DEVICE_PORT = 5006


def render(text: str, path: str) -> None:
    t = text.replace("'", "''")
    p = path.replace("'", "''")
    script = (
        "Add-Type -AssemblyName System.Speech;"
        "$s = New-Object System.Speech.Synthesis.SpeechSynthesizer;"
        "$f = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(16000,"
        "[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen,"
        "[System.Speech.AudioFormat.AudioChannel]::Mono);"
        f"$s.SetOutputToWaveFile('{p}', $f); $s.Speak('{t}'); $s.Dispose()"
    )
    subprocess.run(["powershell", "-NoProfile", "-Command", script], check=True,
                   creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))


def stream(path: str, device_ip: str) -> float:
    with wave.open(path, "rb") as w:
        assert (w.getframerate(), w.getnchannels(), w.getsampwidth()) == (16000, 1, 2)
        pcm = w.readframes(w.getnframes())
    pcm += b"\0" * (-len(pcm) % FRAME_BYTES)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    t0 = time.perf_counter()
    for n, i in enumerate(range(0, len(pcm), FRAME_BYTES)):
        sock.sendto(pcm[i:i + FRAME_BYTES], (device_ip, DEVICE_PORT))
        delay = t0 + (n + 1) * 0.02 - time.perf_counter()
        if delay > 0:
            time.sleep(delay)
    sock.close()
    return len(pcm) / 32000


def say(text: str, device_ip: str) -> float:
    fd, path = tempfile.mkstemp(suffix=".wav")
    os.close(fd)
    try:
        render(text, path)
        return stream(path, device_ip)
    finally:
        os.remove(path)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("text")
    ap.add_argument("--device", default=os.environ.get("MOSAICO_IP", ""))
    a = ap.parse_args()
    if not a.device:
        raise SystemExit("Set --device or MOSAICO_IP")
    print(f"Spoke {say(a.text, a.device):.1f} s on {a.device}")
