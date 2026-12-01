# Sarathy Puck

Custom firmware for the **Waveshare ESP32-S3 AI Smart Speaker**: a LAN voice **puck** that talks to the **Sarathy** backend over WebSocket—wake word, push-to-talk, streaming mic uplink, and TTS playback.

---

## See it work

**[▶ Watch the demo on YouTube](https://www.youtube.com/watch?v=qJJZcjitJ-8)**

[![Sarathy puck demo video](https://img.youtube.com/vi/qJJZcjitJ-8/hqdefault.jpg)](https://www.youtube.com/watch?v=qJJZcjitJ-8)

---

## What this is

| | |
|--|--|
| **Hardware** | Round ESP32-S3 speaker dev kit (mic array, ES8311 DAC, RGB ring, three user keys). |
| **This repo** | ESP-IDF firmware + tooling—not the Sarathy server itself. |
| **Backend** | Your **satellites** service, e.g. `ws://192.168.0.18:18790/satellites/ws?device_id=puck1`. |
| **In one line** | The puck captures speech when you say **hey sarathy** or hold **KEY1**, sends PCM to Sarathy, plays the reply. |

The repo also includes a **mock WebSocket server**, host scripts, wake-word models, and notes from bring-up (`task.md`).

---

## How it works (high level)

```mermaid
flowchart LR
  subgraph You
    W["Say hey_sarathy"]
    P["Hold KEY1 PTT"]
    V["KEY2 / KEY3 volume"]
  end

  subgraph Puck["Puck on Wi‑Fi"]
    LISTEN["listen.start → mic PCM"]
    PLAY["Play TTS PCM"]
  end

  subgraph Sarathy["Sarathy backend"]
    AI["STT · dialog · TTS"]
  end

  W --> LISTEN
  P --> LISTEN
  LISTEN -->|16 kHz binary| AI
  AI -->|JSON + 24 kHz PCM| PLAY
  V -.->|local only| Puck
```

1. **Provision once** — join home Wi‑Fi and set server URL via captive portal (`http://192.168.4.1`).
2. **Stay connected** — WebSocket + `device.hello` → `hello.ok`; ring **green** when idle.
3. **Talk** — wake or PTT → `listen.start` → stream audio → `listen.stop`.
4. **Hear reply** — server sends `tts.sentence` + PCM; ring **green pulse** while speaking.
5. **Volume** — **KEY2** / **KEY3** adjust speaker level (NVS); **beep when idle**, **live level change** while Sarathy TTS is playing.

**LED cheat sheet:** orange = setup · green = ready · red = listening · blue = thinking/reconnect · green pulse = speaking.

---

## Quick start

```bash
./scripts/bootstrap.sh          # once
source scripts/env.sh
./scripts/flash-satellites.sh   # build, flash, monitor
```

- USB port: `/dev/cu.usbmodem1101` (override `ESPPORT`).
- First boot without Wi‑Fi: connect to AP **`Satellites-XXXX`**, open **`http://192.168.4.1`**, save SSID + Sarathy host/port/`puck1`.

---

## Deep dive

Technical detail for firmware, protocol, and backend integration.

| Section | Contents |
|---------|----------|
| [Architecture](#architecture) | Tasks, components, Sarathy stack roles |
| [Physical controls](#physical-controls-firmware-mapping) | Waveshare pinout, KEY1–3, PTT, volume |
| [Provisioning](#boot-and-provisioning) | NVS, portal, defaults |
| [Voice protocol](#satellites-voice-protocol-device--sarathy) | WebSocket JSON + PCM contract |
| [Call sequences](#end-to-end-call-sequences) | Wake, PTT, VAD |
| [Audio pipeline](#audio-pipeline) | 24 kHz I²S, 16 kHz uplink, playback buffer |
| [Wake word](#wake-word-microwakeword) | `hey_sarathy` / TFLite Micro |
| [LED semantics](#led-ring-semantics) | Ring colours |
| [Backend checklist](#integration-checklist-for-sarathy-backend-engineers) | What Sarathy must implement |
| [Security](#security-model) | Trust boundaries, token, privacy |
| [Build & repo](#repository-layout) | Layout, vendor diff |
| [References](#license-and-references) | Links, support |

---

## Architecture

### Role in the Sarathy stack

| Layer | Responsibility |
|--------|----------------|
| **Sarathy backend** | Session hub at `ws://<host>:<port>/satellites/ws?device_id=<id>[&token=...]`. Runs STT/LLM/TTS, drives `state` / `stt.*` / `tts.*`, sends reply PCM. |
| **This firmware** | Wi‑Fi + provisioning, WebSocket client, **16 kHz** uplink, **server-announced** TTS rate, LED ring, **hey_sarathy**, **PTT**, **local volume**. |
| **Host repo tools** | Project-local ESP-IDF, `mock_satellites.py`, `sim_device.py`, flash/monitor scripts. |

### Functional architecture

```mermaid
flowchart TB
  subgraph Device["ESP32-S3 puck"]
    WIFI[Wi‑Fi STA + NVS]
    WS[WebSocket client]
    APP[satellites_app]
    MIC[board_audio ES7210]
    SPK[board_audio ES8311]
    MWW[microwakeword TFLite]
    PTT[board_buttons Key1]
    VOL[KEY2 / KEY3 volume]
    LED[WS2812 ring]
    PLAY[play_task + stream buffer]

    WIFI --> WS
    WS <--> APP
    APP --> MIC
    APP --> SPK
    APP --> LED
    MWW -->|wake_triggered| APP
    PTT -->|hold/release| APP
    VOL --> SPK
    WS -->|binary TTS PCM| PLAY
    PLAY --> SPK
    MIC -->|16 kHz chunks| APP
    MWW -->|reads 16 kHz via callback| MIC
  end

  subgraph Backend["Sarathy satellites service"]
    SRV[WS /satellites/ws]
    STT[STT + dialog]
    TTS[TTS PCM generator]
    SRV --> STT --> TTS
    TTS --> SRV
  end

  WS <-->|JSON + PCM| SRV
```

### FreeRTOS tasks (runtime)

| Task | Purpose |
|------|---------|
| `mic` | When listening: **320 samples @ 16 kHz** every **20 ms** to WebSocket; wake-path **VAD**. |
| `ptt` | **KEY1** hold/release → `listen.start` / `listen.stop`. |
| `vol` | **KEY2/KEY3** volume ± step, NVS; beep if idle, else live DAC during TTS. |
| `play` | TTS PCM from **~96 KB** buffer → I2S; pre-buffer **~150 ms**. |
| `hb` | `heartbeat` every **20 s**. |
| `wake_arm` | After `hello.ok`, delay **3 s**, start `microwakeword`. |
| microwakeword | Mel front-end + streaming TFLite inference. |

---

## Hardware

- **MCU:** ESP32-S3, 16 MB flash, 8 MB **octal** PPSRAM.
- **Mics:** ES7210 @ `0x40`; **Speaker:** ES8311 @ `0x18`; **PA:** TCA9555 **EXIO8**.
- **User input:** **BOOT** (GPIO0), **KEY1–3** (EXIO9–11), **RESET**, battery **PWR** slide.
- **UI:** 7× WS2812 on GPIO38.

**I²S:** single **24 kHz** bus; uplink **downsampled to 16 kHz** for protocol and wake word.

### Physical controls (firmware mapping)

Official pinout:

![Waveshare ESP32-S3-AUDIO-Board — internal interfaces (buttons callout)](docs/ESP32-S3-AUDIO-Board-details-inter.jpg)

*Source: [Waveshare product image](https://www.waveshare.com/img/devkit/ESP32-S3-AUDIO-Board/ESP32-S3-AUDIO-Board-details-inter.jpg).*

Top edge: **PWR** → **RESET** → **BOOT** → **KEY1** → **KEY2** → **KEY3**.

```mermaid
flowchart TB
  subgraph Round["User keys (TCA9555, active low)"]
    direction LR
    K1["KEY1 EXIO9"]
    K2["KEY2 EXIO10"]
    K3["KEY3 EXIO11"]
  end
  K1 --> C3["PTT — hold talk"]
  K2 --> C4["Volume − (step 5, NVS)<br/>beep if idle · live during TTS"]
  K3 --> C5["Volume + (step 5, NVS)<br/>beep if idle · live during TTS"]
```

| Control | Electrical | Firmware |
|---------|------------|----------|
| **PWR** | Battery slide | — |
| **RESET** | Chip reset | Reboot |
| **BOOT** | GPIO0 | Hold @ boot → Wi‑Fi portal; flash download |
| **KEY1** | EXIO9 | **PTT** |
| **KEY2** | EXIO10 | **Volume −** |
| **KEY3** | EXIO11 | **Volume +** |

Speaker **0–100** via ES8311; step in `BOARD_AUDIO_VOL_STEP` (`board_audio.h`, default **5**). **Idle:** KEY2/KEY3 play a short beep at the new level. **During Sarathy TTS:** same keys retarget the DAC immediately (you hear the stream change)—no beep. Still disabled while **listening** (mic uplink). Wake word needs **no button**.

---

## Repository layout

```
firmware/satellites/          ESP-IDF app (flash this)
  main/                         board, Wi‑Fi, NVS, satellites_app
  components/microwakeword/     TFLite wake word
wakeword_model/               hey_sarathy assets
mock_satellites.py              Local protocol mock
sim_device.py                   Protocol test (no HW)
scripts/                        env.sh, flash-satellites.sh
docs/                           Waveshare pinout image
task.md                       Original bring-up spec
```

---

## Boot and provisioning

```mermaid
sequenceDiagram
  participant User
  participant FW as Firmware
  participant NVS
  participant AP as SoftAP portal
  participant Sar as Sarathy backend

  User->>FW: Power on
  FW->>NVS: Load wifi + server + device_id
  alt No Wi‑Fi
    FW->>AP: Satellites-XXXX @ 192.168.4.1
    User->>AP: Portal form → save
  end
  FW->>Sar: WebSocket + device.hello
  Sar->>FW: hello.ok
```

- **Portal:** `http://192.168.4.1`.
- **Defaults:** `192.168.0.18:18790`, `device_id=puck1`, token optional.
- **BOOT @ power-on:** clear Wi‑Fi only → portal again.
- **`WIFI_PS_NONE`** for stable streaming audio.

---

## Satellites voice protocol (device ↔ Sarathy)

**URL:** `ws://<host>:<port>/satellites/ws?device_id=<id>[&token=...]`

Text = JSON; binary = PCM s16le mono.

### Device → server

| `type` | Notes |
|--------|--------|
| `device.hello` | First frame: `device_id`, `fw_version`, caps, `mic_sample_rate`: **16000** |
| `listen.start` | Wake or PTT |
| *(binary)* | **16 kHz**, ~20 ms frames, only while listening |
| `listen.stop` | End utterance (VAD, PTT release, or 30 s) |
| `heartbeat` | Every 20 s |

### Server → device (handled in firmware)

| `type` | Action |
|--------|--------|
| `hello.ok` | TTS sample rate; arm wake engine |
| `state` | LED (`thinking` / `speaking` / `idle`) |
| `tts.sentence` | Unmute; accept following binary |
| *(binary)* | Enqueue to `play_task` |
| `tts.done` | Drain buffer; mute |

Max utterance **30 s**; TTS rate from server; WebSocket text opcodes masked with `& 0x0F`.

---

## End-to-end call sequences

### Wake word path

```mermaid
sequenceDiagram
  participant MWW as microwakeword
  participant APP as satellites_app
  participant WS as WebSocket
  participant Sar as Sarathy

  MWW->>APP: hey_sarathy
  APP->>WS: listen.start
  loop PCM 16 kHz
    APP->>WS: binary
  end
  APP->>WS: listen.stop
  Sar->>WS: tts.sentence + PCM
```

**Wake VAD:** 700 ms grace after wake → speech threshold → **800 ms** silence to stop (or **5 s** no speech timeout).

### PTT path

Hold **KEY1** → `listen.start`; release → `listen.stop` (no silence auto-stop).

---

## Audio pipeline

```mermaid
flowchart LR
  ES7210[ES7210 24 kHz] --> DS[→ 16 kHz + gain]
  DS --> WSOUT[WebSocket uplink]
  DS --> MWW[microWakeWord]
  WSIN[TTS PCM] --> BUF[stream buffer] --> ES8311[ES8311 out]
```

Shared **24 kHz** I²S; mic mutex; playback decoupled from Wi‑Fi RX; speaker muted unless TTS or volume beep.

---

## Wake word (microWakeWord)

- Model **hey_sarathy** in `wakeword_model/` (embedded in `microwakeword` component).
- TFLite Micro + vendored mel frontend (not ESP-SR WakeNet).
- Starts after **`hello.ok`** (+ 3 s); **paused** while listening; **2.5 s** cooldown before re-arm.

---

## LED ring semantics

| Pattern | Meaning |
|---------|---------|
| Orange pulse | Provisioning |
| Steady green | Idle / connected |
| Red pulse | Listening |
| Blue pulse | Thinking / reconnecting |
| Green pulse | Speaking |

---

## Integration checklist for Sarathy backend engineers

1. WS on `/satellites/ws` with `device_id` (+ `token` if required).
2. `device.hello` → `hello.ok` with `tts.sample_rate` (e.g. 24000).
3. On `listen.start`, accept **16 kHz** binary until `listen.stop`.
4. Reply: `state` → `tts.sentence` → PCM chunks → `tts.done`.
5. Tolerate `heartbeat` every 20 s.

**Device-only (not on wire):** speaker volume via **KEY2/KEY3** and NVS `spk_vol`. No server volume command in v0.1.0.

Mock: `python mock_satellites.py` (port **18792**, optional `dev-token`).

---

## Security model

**Split trust:** puck = LAN edge client; **Sarathy** enforces `device_id` + optional **`token`** on WebSocket connect; secrets in **NVS** (`sat_cfg`); uplink only between **`listen.start`** / **`listen.stop`**; wake word **on-device**.

| Topic | v0.1.0 behaviour |
|--------|------------------|
| Transport | **`ws://`** on LAN (no `wss` in firmware yet) |
| Provisioning | Open soft AP + HTTP portal (setup window only) |
| Token | Optional query param; stored in NVS |
| Privacy | No mic stream except explicit listen window |

```mermaid
flowchart LR
  Puck[NVS + puck] -->|ws JSON/PCM| GW[Sarathy gateway]
  GW --> AUTH[device_id + token]
  AUTH --> PIPE[STT / TTS]
```

Backend should rate-limit, audit `device.hello`, and prefer **TLS** termination on the server. Full threat notes (flash encryption, OTA, etc.) remain **out of scope** for v1—see prior design intent in `task.md`.

---

## Build, flash, monitor

```bash
source scripts/env.sh
./scripts/flash-satellites.sh
```

Serial **115200**; vendor backup restore per `task.md` / `backups/`.

---

## What changed vs vendor / xiaozhi

| Area | Change |
|------|--------|
| Transport | **satellites WebSocket** (not xiaozhi cloud) |
| Wake | **microWakeWord** `hey_sarathy` |
| Input | Wake + **PTT** + **volume keys** |
| Audio | 24 kHz shared I²S, buffered TTS, 16 kHz uplink |

---

## License and references

- **Demo:** [YouTube — Sarathy puck](https://www.youtube.com/watch?v=qJJZcjitJ-8)
- **Board:** [Waveshare ESP32-S3 Audio / AI Speaker](https://www.waveshare.com/)
- **Protocol:** `task.md` §6 (baseline)
- **Wake word:** microWakeWord / ESPHome-style streaming (vendored in-tree)

For debugging: serial log from `listen.start` through `tts.done`, plus `device_id` and server URL from NVS/portal.