# app_audio

Device-only voice link to the laptop bridge over Wi-Fi (UDP).

- **Uplink:** mic (ES8311, 30 dB gain) -> 16 kHz mono s16le, 20 ms / 640-byte datagrams
  -> `peer_ip:peer_port` (default 5005).
- **Downlink:** datagrams received on `local_port` (default 5006) -> 800 ms ring buffer
  (PSRAM) with a 100 ms prebuffer -> speaker (volume 70). Silence is written on underrun so
  playback stays paced.
- **Echo gate:** the mic uplink is muted while speaker audio arrived in the last 300 ms, so
  the agent does not transcribe its own voice. Half-duplex by design.
- Logs `tx/gated/rx/dropped/underruns` every 5 s.

Single instance; `app_audio_start()` is called once from task context after esp_netif is
initialized (after `app_net_start()`), and the three tasks run until reboot. The codec runs at
16 kHz stereo (BSP slot layout) and is down/up-mixed in software.

Dependencies: `esp-mosaico-bsp` (codec), `esp_codec_dev`, `lwip`, `esp_timer`, FreeRTOS.
Laptop-side check without Agora: `tools/voice/audio_check.py`.
