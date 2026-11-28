# SIGNAL — a BIM communication assistant that knows when it doesn't understand

**Agora Physical AI Hackathon Malaysia 2026 · Track: Social Impact**

A deaf patient walks up to a clinic counter. The receptionist doesn't know Malaysian Sign Language (BIM). Today that means writing on paper, miming, or waiting for an interpreter who isn't there.

SIGNAL is a counter-top device built on **ESP-Mosaico** and **Agora Conversational AI** that makes that conversation work in both directions:

- **Deaf user → hearing person:** the user signs, SIGNAL recognises the BIM sign, shows it on the Mosaico screen and **speaks it aloud**.
- **Hearing person → deaf user:** the receptionist just talks; Agora turns their speech into **live captions** on the Mosaico.
- **When it isn't sure, it says so.** Every recognition carries a confidence score. Low confidence never gets spoken; the device asks the user to sign again instead of guessing.

> We don't pretend AI understands every sign. We built a device that recognises a validated set of BIM signs, speaks them, captions the reply, and knows when it doesn't understand.

---

## Demo

- Demo video: `<link>`
- Scenario: deaf patient at clinic reception — HELP → receptionist replies (captioned) → PAIN → low-confidence retry → THANK YOU.

## What it does

| Feature | Status |
|---|---|
| BIM sign recognition (7 signs + "no sign") with confidence | ✅ Working (laptop camera) |
| Result shown on ESP-Mosaico: phrase, sign, confidence, colour (green / yellow / red) | ✅ Working |
| Signed phrase spoken aloud through the Mosaico via Agora | ✅ Working |
| Hearing person's speech captioned on the Mosaico via Agora STT | ✅ Working |
| Confidence-aware behaviour: speak only when confident, ask to repeat otherwise | ✅ Working |
| Video from the Mosaico camera module | 🚧 Module detected and sensor responds; frame capture not yet working |

**Supported signs:** HELP, PAIN, WATER, TOILET, YES, NO, THANK YOU (+ NONE, a rest/background class).

| Sign | Spoken phrase |
|---|---|
| HELP | "I need help, please." |
| PAIN | "I am in pain." |
| WATER | "Can I have some water?" |
| TOILET | "Where is the toilet?" |
| YES / NO | "Yes." / "No." |
| THANK YOU | "Thank you." |

## Architecture

![SIGNAL architecture](architecture.png)

```mermaid
flowchart LR
    U[Deaf user signs] --> CAM[Camera<br/>laptop webcam]
    subgraph LAPTOP[Laptop · sign.py]
        CAM --> MP[MediaPipe Hands<br/>21 landmarks × 2 hands]
        MP --> NORM[Normalise<br/>wrist-relative, scale-invariant]
        NORM --> RF[Random Forest classifier]
        RF --> SMOOTH[Average over 8 frames<br/>+ confidence]
        SMOOTH --> API[HTTP server<br/>GET /latest]
    end
    API -- "Wi-Fi, polled every 300 ms" --> NET
    subgraph MOSAICO[ESP-Mosaico · SIGNAL IDEA]
        NET[app_net<br/>Wi-Fi + HTTP + cJSON] --> UI[app_signal · GSP UI<br/>phrase · sign · confidence · colour]
        NET --> RELAY[Agora relay]
        MIC[Microphone] --> RTC
        RTC --> SPK[Speaker]
        RTC --> CAP[Live captions on screen]
        RELAY --> RTC[Agora RTC channel]
    end
    RTC <--> AGENT[Agora Conversational AI agent<br/>STT · LLM relay · TTS]
    H[Hearing person speaks] --> MIC
    SPK --> H2[Hearing person hears phrase]
```

### How a sign becomes speech

1. **Capture** — camera frames are read with OpenCV.
2. **Hand landmarks** — MediaPipe Hands extracts 21 3-D landmarks per hand (up to 2 hands → 126 features).
3. **Normalise** — landmarks are made relative to the wrist and scaled by hand size, so position and distance from the camera matter less.
4. **Classify** — a Random Forest (300 trees) outputs a probability for every sign.
5. **Smooth + confidence** — probabilities are averaged over 8 frames. A sign is sent once; the hand must drop (or rest) before the same sign fires again.
6. **Decide**
   - ≥ 80 % → **high**: green, phrase shown and spoken.
   - 50–80 % → **medium**: yellow, "Did you mean …?", not spoken.
   - < 50 % → **low**: red, "Not sure. Please sign again.", not spoken.
7. **Deliver** — the result is published at `GET /latest` as JSON; the Mosaico polls it, updates the screen and sends high-confidence phrases to the Agora agent to speak.

Example `/latest` response:

```json
{"seq": 3, "sign": "HELP", "phrase": "I need help, please.", "conf": 0.93, "level": "high",
 "candidates": [["HELP", 0.93], ["PAIN", 0.05], ["WATER", 0.02]]}
```

### Why Agora is central

The hearing side of the conversation runs entirely on Agora. The Mosaico joins an Agora RTC channel with an Agent Studio voice agent: its **speech-to-text** produces the captions the deaf user reads, and its **text-to-speech** gives the deaf user a voice through the Mosaico speaker. The agent is configured as a **relay only** — it repeats the signed phrase and never answers the hearing person on its own, so the AI never puts words in the user's mouth.

### Responsibilities

| Component | Role |
|---|---|
| ESP-Mosaico (ESP32-S31) | Display, speaker, microphone, Wi-Fi, Agora RTC client, physical interface |
| `projects/signal` (ESP-IDF + GSP) | `app_net`: Wi-Fi + HTTP polling + JSON. `app_signal`: on-screen UI. Agora integration for voice and captions |
| Laptop (`sign.py`) | Camera, MediaPipe, classifier, confidence logic, HTTP API |
| Agora Conversational AI (Agent Studio) | Speech-to-text captions, text-to-speech voice, relay-only agent |

## Repository layout

```
sign.py                 Laptop vision: collect data, train, run live + HTTP API
data/                   Recorded landmark samples (<SIGN>__<signer>__<time>.npy)
model.pkl               Trained classifier
projects/signal/        ESP-Mosaico IDEA (built with esp-mosaico-vibe)
  main/main.c           Startup; LAPTOP_IP / WIFI_SSID / WIFI_PASSWORD constants
  components/app_net/   Wi-Fi, HTTP polling, JSON parsing
  components/app_signal/ GSP UI
```

## Running it

### Laptop (Windows, Python 3.12)

```powershell
py -3.12 -m pip install mediapipe==0.10.14 opencv-python scikit-learn numpy

py -3.12 sign.py collect HELP <your-name>     # repeat for each sign, per signer
py -3.12 sign.py collect NONE <your-name>     # resting / random hands
py -3.12 sign.py train                         # prints accuracy on held-out signers
py -3.12 sign.py run                           # live; press q to quit
```

`sign.py run` prints the address the Mosaico should poll. Allow inbound TCP 8000 in Windows Firewall. Options: `CAM=<index or stream URL>`, `SPEAK=0` to turn off the laptop voice fallback.

Test without a camera: `py -3.12 sign.py serve`, then open `http://<laptop-ip>:8000/test?sign=HELP&conf=0.95`.

### ESP-Mosaico

Built with [esp-mosaico-vibe](https://github.com/esp-mosaico/esp-mosaico-vibe) (ESP-IDF pinned at `7b9cc1ac`, target `esp32s31`).

1. Set `LAPTOP_IP`, `WIFI_SSID`, `WIFI_PASSWORD` in `projects/signal/main/main.c` (laptop and Mosaico on the same network; a phone hotspot avoids guest-Wi-Fi isolation).
2. Configure your Agora App ID / token and Agent Studio agent.
3. Device in Vibe Mode, connected by USB:
   ```
   python mosaico.py iris system-update --project projects/signal
   ```

## Testing and honesty about accuracy

- Training data came from our own team members. The classifier is evaluated **leave-one-signer-out**: trained on everyone except one person and tested on that person, so accuracy is not inflated by testing on the same hands it trained on.
- Accuracy is good for clear, deliberate signs and drops with fast or unusual hand positions. That is exactly why the confidence check exists.
- These are isolated signs, not sentence translation. BIM grammar, facial expression and continuous signing are out of scope for this prototype.
- Signs should be validated with deaf BIM users before any real deployment.

## Limitations

- Vision runs on the laptop; the Mosaico camera module is detected and its SC101IOT sensor responds, but frames do not yet reach the chip.
- Small vocabulary (7 signs) and a small dataset from a few signers.
- Mostly static hand shapes; signs that depend on movement are less reliable.
- Not a replacement for a professional interpreter, and it does not give medical advice.

## Next steps

1. On-device camera capture on the Mosaico.
2. More signs, recorded with and validated by deaf BIM users.
3. Movement-aware model (short landmark sequences) for dynamic signs.
4. **Human fallback:** when confidence stays low, start an Agora video call to a remote BIM interpreter from the device.
5. Scenario modes (clinic, counter, emergency) with structured follow-up questions.

## Built with

ESP-Mosaico · ESP-IDF · GSP · Agora Conversational AI / RTC · Python · MediaPipe · OpenCV · scikit-learn

## Team

- `<name>` — `<role>`
- `<name>` — `<role>`
