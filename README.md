# Sarathy Puck — Waveshare ESP32-S3 satellites firmware

Custom ESP-IDF firmware for the **Waveshare ESP32-S3 AI Smart Speaker** board. Each puck is a voice edge node that joins your LAN, opens a long-lived **WebSocket** to the **Sarathy backend** (satellites voice service), streams uplink speech as PCM, and plays downlink TTS audio. Local **wake word** and **push-to-talk (PTT)** both enter the same capture path on the device.

This repository holds the firmware project, host tooling, a protocol mock server, and a backup of the vendor flash image.

---

## Role in the Sarathy stack

| Layer | Responsibility |
|--------|----------------|
| **Sarathy backend** | Session hub at `ws://<host>:<port>/satellites/ws?device_id=<id>[&token=...]`. Runs STT/LLM/TTS (or your pipeline), drives `state` / `stt.*` / `tts.*`, sends reply PCM. |
| **This firmware** | Wi‑Fi + provisioning, WebSocket client, mic capture at **16 kHz**, speaker playback at **server-announced sample rate** (typically 24 kHz), LED ring, on-device **hey_sarathy** wake word, optional PTT button. |
| **Host repo tools** | Project-local ESP-IDF, `mock_satellites.py` for offline protocol checks, `sim_device.py`, flash/monitor scripts. |

Production pucks are configured for a backend such as:

`ws://192.168.0.18:18790/satellites/ws?device_id=puck1`

Credentials and server host live in **NVS**, set once via the onboard captive portal.

---

## Hardware (verified target)

- **MCU:** ESP32-S3, 16 MB flash, 8 MB **octal** PPSRAM (required in Kconfig).
- **Mics:** ES7210 @ I²C `0x40`, dual-mic array; firmware uses one channel.
- **Speaker:** ES8311 DAC @ `0x18`, NS4150 PA enable via **TCA9555** @ `0x20` (EXIO8 / port1 bit0).
- **User input:** **BOOT** (GPIO0 — provisioning + flash), three TCA9555 keys (one used for PTT), **RESET**.
- **UI:** 7× WS2812 ring on GPIO38 (no display).

**I²S (shared bus):** ES7210 and ES8311 must agree on a single hardware rate — firmware runs the link at **24 kHz** and **downsamples uplink to 16 kHz** for the protocol and wake engine.

### Physical controls (firmware mapping)

Waveshare boards expose **RESET**, **BOOT** (ESP32 GPIO0), a **battery power slide**, and **three round user keys** on the **TCA9555** I/O expander. Silkscreen may say Key1–Key3; **left-to-right order on the PCB can differ by batch**—below we map **logical Key1–Key3** (as in `board_buttons.c`) to behaviour. On our bench unit, **Key1 (EXIO9)** matched the **farthest** round key for PTT.

```mermaid
flowchart TB
  subgraph Controls["Waveshare ESP32-S3 AI Smart Speaker — controls"]
    direction TB

    subgraph Power["Power"]
      SLIDE["⏻ Battery slide switch"]
    end

    subgraph MCU["ESP32 (direct GPIO)"]
      RESET["RESET — momentary"]
      BOOT["BOOT — momentary<br/>(near USB-C)"]
    end

    subgraph Round["User keys (TCA9555 @ 0x20, active low)"]
      direction LR
      K1["Key1<br/>EXIO9 · port1 bit1"]
      K2["Key2<br/>port1 bit2*"]
      K3["Key3<br/>port1 bit3*"]
    end
  end

  SLIDE --> C0["Hardware: battery path ON/OFF<br/><b>Firmware:</b> not used"]

  RESET --> C1["<b>Firmware:</b> reboot MCU only<br/>No voice / Wi‑Fi action"]

  BOOT --> C2["<b>At power-on, held:</b> erase Wi‑Fi NVS → setup portal<br/><b>Else:</b> unused at runtime<br/><b>Flash mode:</b> hold + reset (download)"]

  K1 --> C3["<b>Firmware today:</b> PTT — hold = listen.start,<br/>release = listen.stop"]
  K2 --> C4["<b>Firmware today:</b> no op<br/><b>Planned:</b> volume down"]
  K3 --> C5["<b>Firmware today:</b> no op<br/><b>Planned:</b> volume up"]

  style C3 fill:#2d5016,color:#fff
  style C4 fill:#333,color:#aaa
  style C5 fill:#333,color:#aaa
```

`*` Key2/Key3 **port bits are placeholders** until confirmed against Waveshare schematics; only **Key1** is wired in `firmware/satellites/main/board_buttons.c` today.

| Control | Electrical | Sarathy firmware (v0.1.0) | Planned extension |
|---------|------------|-----------------------------|-------------------|
| Battery slide | Mechanical power | — | — |
| **RESET** | ESP reset | Reboot | — |
| **BOOT** | GPIO0 | Hold @ boot → Wi‑Fi portal; esptool flash | — |
| **Key1** | TCA9555 EXIO9 | **Push-to-talk** (hold talk) | — |
| **Key2** | TCA9555 TBD | — | **Volume −** (local `esp_codec_dev_set_out_vol`) |
| **Key3** | TCA9555 TBD | — | **Volume +** |

To extend this diagram when volume lands: fill in the confirmed Key2/Key3 bits in `board_buttons.c`, change the **Planned** callouts to live behaviour, and add optional **NVS persistence** for level in the Key2/Key3 callout boxes.

**ASCII sketch (not to scale)**

```
  [ Battery slide ]    [RESET]  [BOOT]     ( ● )    ( ● )    ( ● )
      power only          |        |         Key3     Key2     Key1
                          |        |       (future)  (future)   PTT
                          +--------+ USB-C side of board
```

Wake word **hey_sarathy** needs **no button** — microphone stays hot for on-device inference only until a wake hit opens the listen window.

---

## Repository layout

```
firmware/satellites/          ESP-IDF app (this is what you flash)
  main/                         Board, Wi‑Fi portal, NVS, satellites_app
  components/microwakeword/     TFLite Micro wake word (streaming inference)
wakeword_model/               Embedded hey_sarathy .tflite + .json
mock_satellites.py              Local WebSocket server (task.md reference)
sim_device.py                   Protocol smoke test (no hardware)
scripts/                        env.sh, bootstrap.sh, flash-satellites.sh
backups/                        Vendor flash backup (not in git by default)
tools/esp-idf, .espressif/      Project-local toolchain (after bootstrap)
task.md                       Original bring-up specification
```

---

## Functional architecture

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
    LED[WS2812 ring]
    PLAY[play_task + stream buffer]

    WIFI --> WS
    WS <--> APP
    APP --> MIC
    APP --> SPK
    APP --> LED
    MWW -->|wake_triggered| APP
    PTT -->|hold/release| APP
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
| `mic` | When `listen.start` is active: read **320 samples @ 16 kHz** every **20 ms**, send WebSocket **binary** frames; run wake-path **VAD** (silence end, timeouts). |
| `ptt` | Poll TCA9555 Key1; hold = `listen.start` (no auto-silence), release = `listen.stop`. |
| `play` | Drain TTS PCM from a **~96 KB** stream buffer into I2S; pre-buffer ~**150 ms**; mute after `tts.done` + queue empty. |
| `hb` | `heartbeat` JSON every **20 s** while connected. |
| `wake_arm` | After `hello.ok`, delay **3 s**, then start `microwakeword`. |
| microwakeword | Reader + inference tasks (mel front-end + TFLite streaming model). |

---

## Boot and provisioning

```mermaid
sequenceDiagram
  participant User
  participant FW as Firmware
  participant NVS
  participant AP as SoftAP portal
  participant LAN as Home Wi‑Fi
  participant Sar as Sarathy backend

  User->>FW: Power on (hold BOOT = clear Wi‑Fi only)
  FW->>NVS: Load wifi + srv_host + device_id + token
  alt No Wi‑Fi in NVS
    FW->>AP: Satellites-XXXX @ 192.168.4.1
    User->>AP: HTTP form (SSID, server, puck1, …)
    AP->>NVS: Save and reboot
  end
  FW->>LAN: STA connect
  FW->>Sar: WebSocket connect
  FW->>Sar: device.hello
  Sar->>FW: hello.ok (TTS sample_rate, …)
  Note over FW: Arm wake engine after delay
```

- **Portal:** `http://192.168.4.1` while AP `Satellites-<suffix>` is up.
- **Defaults** (if keys missing): host `192.168.0.18`, port `18790`, `device_id` `puck1`, no token.
- **Migration:** old mock lab values (`192.168.0.56` / `18792`, MAC-style ids, `dev-token`) are rewritten to the Sarathy defaults on boot.
- **Wi‑Fi power save** is disabled (`WIFI_PS_NONE`) to reduce audio gaps during TTS.

---

## Satellites voice protocol (device ↔ Sarathy)

One WebSocket per device. **Text** = single JSON object (UTF-8). **Binary** = PCM s16le mono; meaning follows the latest JSON (uplink vs downlink).

**URL**

```
ws://<host>:<port>/satellites/ws?device_id=<id>
ws://<host>:<port>/satellites/ws?device_id=<id>&token=<token>   # if required
```

### Device → server

| `type` | When | Payload notes |
|--------|------|----------------|
| `device.hello` | First frame after connect | `device_id`, `fw_version`, `capabilities` [`audio.in`, `audio.out`, `led.ring`], `mic_sample_rate`: **16000** |
| `listen.start` | Wake or PTT pressed | `{}` |
| *(binary)* | Between start/stop | **16 kHz**, mono, s16le, **~20 ms** frames (320 samples) |
| `listen.stop` | VAD / PTT release / 30 s cap | `{}` |
| `heartbeat` | Every 20 s | `{}` |

### Server → device (handled in firmware)

| `type` | Firmware action |
|--------|------------------|
| `hello.ok` | Parse `tts.sample_rate`, configure DAC; schedule wake engine. |
| `state` | `thinking` / `speaking` / `idle` → LED; **ignore** server `listening` while not capturing locally. |
| `tts.sentence` | Unmute speaker, set rate if present, accept following binary PCM. |
| *(binary)* | Enqueue to `play_task` (only after `tts.sentence`). |
| `tts.done` | Mark stream end; mute when buffer drains. |

Other message types from the spec (`stt.partial`, `stt.final`, `tts.sentence_end`, `error`, …) are valid on the wire for the backend but are **not** required for playback on the puck beyond the sequence above.

**Rules implemented**

- Max utterance **30 s**.
- TTS rate from `hello.ok` / `tts.sentence`, not hardcoded.
- WebSocket client reconnects (library backoff); token preserved in NVS.
- Opcodes: firmware masks `op_code & 0x0F` so FIN+text (`0x81`) parses correctly.

---

## End-to-end call sequences

### Wake word path

```mermaid
sequenceDiagram
  participant MWW as microwakeword
  participant APP as satellites_app
  participant WS as WebSocket
  participant Sar as Sarathy backend

  MWW->>APP: wake_triggered() (hey_sarathy)
  APP->>APP: Pause wake engine, LED listening
  APP->>WS: listen.start
  loop Every 20 ms
    APP->>WS: binary PCM 16 kHz
    APP->>APP: VAD (see below)
  end
  APP->>WS: listen.stop
  Sar->>WS: state thinking
  Sar->>WS: stt.final (optional)
  Sar->>WS: state speaking, tts.sentence
  Sar->>WS: binary PCM 24 kHz
  Sar->>WS: tts.done, state idle
  APP->>APP: Resume wake after cooldown
```

**Wake-path VAD (post–wake-word)**

After `listen.start` from wake:

1. **700 ms grace** — ignore energy (wake-phrase tail).
2. Speech when mean \|sample\| ≥ **900** (`SPEECH_ABS_MEAN`).
3. End when **800 ms** of silence (mean < **600**) after speech was seen.
4. If no speech within **5 s**, auto `listen.stop`.
5. **2.5 s** cooldown before another wake detection.

### PTT path

```mermaid
sequenceDiagram
  participant Key as User key (TCA9555)
  participant APP as satellites_app
  participant WS as WebSocket

  Key->>APP: Key down (debounced)
  APP->>WS: listen.start
  loop While held
    APP->>WS: binary PCM
  end
  Key->>APP: Key up
  APP->>WS: listen.stop
```

PTT does **not** use silence-based stop; only release or the 30 s limit.

---

## Audio pipeline (the “mic thingy”)

```mermaid
flowchart LR
  subgraph HW["Hardware 24 kHz I2S TDM"]
    ES7210[ES7210 4-ch TDM in]
    ES8311[ES8311 DAC out]
  end

  subgraph Uplink["Uplink to Sarathy"]
    READ[esp_codec_dev_read]
    DS[3-tap LPF + 24→16 k decimate]
    G4[Software gain ×4]
    WSOUT[WS binary 16 kHz]
  end

  subgraph Wake["Wake word"]
    MEL[microfrontend mel]
    TFL[TFLite streaming model]
  end

  subgraph Downlink["TTS playback"]
    SB[96 KiB stream buffer]
    PRIME[Pre-buffer 150 ms]
    WRITE[esp_codec_dev_write]
  end

  ES7210 --> READ --> DS --> G4
  G4 --> WSOUT
  G4 --> MEL --> TFL
  SB --> PRIME --> WRITE --> ES8311
```

Design points:

- **Single I²S clock domain at 24 kHz** — required for ES7210 + ES8311 coexistence (pattern from Waveshare/xiaozhi board support).
- **Uplink contract is 16 kHz** — downsample in `board_audio_read_pcm()` with **~30 dB** codec gain + **×4** software gain for usable STT levels.
- **Mutex** on mic reads so wake inference and `mic` task do not stomp ES7210.
- **Playback** decouples WebSocket RX from I2S via `play_task` to absorb Wi‑Fi jitter; logs **PCM gap** warnings; keeps **16-bit alignment** across fragmented WS frames.
- Speaker **muted** when idle; unmute on `tts.sentence`.

---

## Wake word (microWakeWord)

- **Model:** `hey_sarathy` — assets in `wakeword_model/` (embedded `.tflite` + `.json` in the `microwakeword` component).
- **Runtime:** TensorFlow Lite Micro + vendored **microfrontend** mel pipeline (not ESP-SR / WakeNet).
- **Inference:** Streaming windows; parameters (`probability_cutoff`, `sliding_window_size`, arena size, step ms) from embedded JSON.
- **Lifecycle:** Started only after **`hello.ok`** (+ 3 s arm delay). **Paused** during `listen.start` … `listen.stop`. Resumed after **2.5 s** timer (`schedule_wake_resume`).
- **Detection callback:** `wake_triggered()` → same `start_listen(true)` as protocol expects.

---

## LED ring semantics

| Pattern | Mode |
|---------|------|
| Orange pulse | Provisioning (soft AP) |
| Steady green | Idle / connected |
| Red pulse | Local listening |
| Blue pulse | Thinking / reconnecting |
| Green pulse | Speaking (server TTS) |
| Orange/red error | Error / missing server host |

While the device is capturing from wake/PTT, **local** red listening takes precedence over server `state: listening`.

---

## Integration checklist for Sarathy backend engineers

Your service should:

1. Accept WebSocket upgrade on `/satellites/ws` with `device_id` (and `token` if you enforce auth).
2. Reply to `device.hello` with `hello.ok` including **`tts.sample_rate`** (e.g. 24000) and `stt.sample_rate` 16000.
3. On `listen.start`, treat following **binary** as **16 kHz** mono s16le until `listen.stop`.
4. Reply with `state` transitions, then `tts.sentence` **before** any TTS binary chunks, then `tts.done`.
5. Tolerate `heartbeat` every 20 s.

**Not implemented on device (server-only or future):**

- Volume commands over WebSocket — playback level is fixed in codec (~65/100) unless you attenuate PCM server-side or extend the protocol.
- `stt.partial` display, OTA, Opus, BLE provisioning.

Reference mock: `python mock_satellites.py` (port **18792**, optional `dev-token`) implements the happy-path reply (including a test tone) for bench testing.

---

## Security model

Security is **split by design**: the puck is a **LAN edge client** with **minimal secrets on flash**, **gated uplink**, and **server-side authorization**. Sarathy is expected to enforce identity, session policy, and (in production) transport protection. The firmware bakes in **where secrets live**, **when audio leaves the device**, and **how the backend identifies the puck**—not a full zero-trust stack on its own.

### Trust boundaries

```mermaid
flowchart TB
  subgraph Physical["Physical trust"]
    USB[USB flash / serial]
    BOOT[BOOT at power-on]
  end

  subgraph Provision["Provisioning window (high risk)"]
    AP[Open SoftAP Satellites-XXXX]
    HTTP[HTTP portal 192.168.4.1]
    AP --> HTTP
  end

  subgraph Device["Puck (NVS partition sat_cfg)"]
    WIFI_SEC[Wi‑Fi PSK]
    TOK[Optional WS token]
    META[Server host, device_id]
  end

  subgraph LAN["Home / office LAN"]
    WS_PLAIN[WebSocket ws:// PCM + JSON]
  end

  subgraph Sarathy["Sarathy backend (policy enforcement)"]
    AUTH[device_id + token gate]
    SESS[Session + STT/TTS pipeline]
  end

  BOOT -->|clear Wi‑Fi only| Device
  HTTP -->|one-time write| Device
  Device --> WS_PLAIN
  WS_PLAIN --> AUTH --> SESS
```

| Zone | Trust assumption |
|------|------------------|
| **Provisioning AP** | Anyone in RF range can join **open** Wi‑Fi and POST credentials to the portal. Treat this as a **short, intentional exposure** during setup only. |
| **Home LAN** | Firmware uses **`ws://`** (no TLS in-tree). Confidentiality and integrity on the wire depend on **network isolation** or on **`wss://`** support added later (URI + certs). |
| **Sarathy backend** | **Authoritative** for “is this `device_id` allowed?” and “is this `token` valid?”. Rejects unknown clients before audio is processed. |
| **Physical possession** | USB/JTAG allows flash read and NVS inspection on an unsecured bench; not mitigated in v1 (no flash encryption / secure boot in app scope). |

### Identity and authentication (baked into the protocol)

1. **`device_id`** — stable logical identity (e.g. `puck1`). Sent in the WebSocket query string and again in `device.hello`. Backend should **bind sessions to this id** and reject duplicate or unknown ids per your policy.

2. **Optional `token`** — if set in NVS, firmware appends `&token=<value>` to the WebSocket URL only (never logged in `device.hello` JSON). Empty token **erases** the NVS key so old lab tokens do not linger. Sarathy should validate the token **at connection time** (mock closes with **4401** on mismatch).

3. **`device.hello`** — capability advertisement (`audio.in`, `audio.out`, `led.ring`) and `fw_version`; useful for auditing and feature gating, not a cryptographic attestation.

**Shared secret model:** one token per puck (or per tenant) in NVS is a **bearer credential**. Rotation = update via portal or NVS and redeploy server allowlist.

### Credential storage (device)

| Secret | Storage | Notes |
|--------|---------|--------|
| Wi‑Fi SSID / PSK | NVS `sat_cfg` | Written only through the portal; STA uses **WPA2-PSK**. |
| WebSocket token | NVS `token` | Optional; omitted from URL when blank. |
| Server host / port / `device_id` | NVS | Not secret; prevent misconfiguration via migration from old mock hosts. |

Secrets are **not** in the git repo. The captive portal form uses `type=password` for Wi‑Fi only on the HTML side; submission is still **cleartext HTTP** on the open AP—do not provision in untrusted public spaces.

**BOOT held at power-on** clears **Wi‑Fi keys only** (forces portal); it does **not** wipe server token or `device_id`, so a user can re-home Wi‑Fi without re-typing Sarathy pairing unless you change that policy.

### Privacy and audio exposure

Security for voice is **behavioral**, not encrypted-at-rest on the device:

- **Wake word** runs **entirely on-device** (TFLite). No uplink until `wake_triggered()` → `listen.start`.
- **PTT** uplink starts only on key hold after the user action.
- **Binary PCM** is sent **only** between `listen.start` and `listen.stop` (max **30 s** per utterance).
- **Downlink** PCM is played when announced by `tts.sentence`; firmware drops binary frames that arrive without that guard.

This limits accidental “always-on streaming” to the explicit listen window—backend should still treat stored audio under your data-retention rules.

### Transport and network

- Current builds connect with **`esp_websocket_client`** to a plain **`ws://`** URI. On a shared LAN, JSON and PCM are **visible to any host that can capture traffic**. Mitigations: VLAN, private SSID, VPN tailnet, or future **`wss://`** with server TLS and (if needed) certificate pinning in firmware.
- **`WIFI_PS_NONE`** trades power for predictable audio; it does not affect auth but reduces “silent disconnect” attacks on long sessions.
- WebSocket **reconnect** reuses NVS token and `device_id`; backend should treat reconnect as **new session** or resume via `hello.ok` / `session_id` per your policy.

### Sarathy backend responsibilities (architecture)

Recommended enforcement layered **on top of** the puck behaviour:

| Control | Where |
|---------|--------|
| Validate `device_id` + `token` on WS handshake | Gateway / satellites service |
| Rate-limit connections and heartbeats per id | Server |
| Authorize which ids may send `listen.start` | Server session state machine |
| TLS termination (`wss`) | Reverse proxy or native WS server |
| Audit logging of `device.hello` + IP | Server |
| Token issuance & rotation | Your admin / provisioning system (not the puck) |

The puck does **not** implement `error` with `recoverable: false` halt logic from the full `task.md` spec yet; fatal server-driven lockout would be a small firmware addition if required.

### Mock / lab vs production

| | **mock_satellites.py** | **Production Sarathy** |
|--|------------------------|-------------------------|
| Token | Hard-coded `dev-token` | Your secret per puck or tenant |
| Transport | Local, often HTTP/WS | Prefer TLS or trusted LAN |
| Purpose | Pipeline test | Policy + privacy commitments |

Firmware **migrates** away from mock host/port/token defaults so a flashed puck does not keep calling a dev server by accident—a **supply-chain / misconfiguration** guard, not cryptographic proof.

### Explicitly out of scope (v1 firmware)

- TLS / `wss://`, cert store, pinning
- Secure Boot, flash encryption, encrypted NVS
- OTA signature verify
- BLE provisioning, pairing codes on the portal AP
- Per-message signing or JWT inside JSON frames

Those can be layered later; the current architecture leaves **auth at the WebSocket edge** and **secrets in NVS** so Sarathy can own policy without reflashing for every password rotation (token/host via portal).

---

## Build, flash, monitor

All tooling is **project-local** (no `~/esp` requirement):

```bash
# Once
./scripts/bootstrap.sh

# Each shell
source scripts/env.sh
./scripts/flash-satellites.sh    # build + flash + monitor
# or
./scripts/monitor-satellites.sh
```

Default port: `/dev/cu.usbmodem1101` (USB-JTAG). Override with `ESPPORT=...`.

**Serial:** 115200 baud. Boot line reports compile time and ELF SHA256.

**Vendor restore:** use `backups/waveshare-vendor-backup.bin` with `esptool write_flash` only after verifying SHA/size (see `task.md`).

---

## What changed vs vendor / xiaozhi

| Area | Change |
|------|--------|
| Transport | Removed xiaozhi cloud protocol; **satellites WebSocket** only. |
| Wake | **microWakeWord** + `hey_sarathy` instead of ESP-SR WakeNet. |
| Triggers | Wake word **plus** TCA9555 **PTT** (task v1 was wake-only). |
| Audio | Custom **24 kHz shared I²S**, **16 kHz uplink** resampler, mutex, buffered **TTS** path. |
| Network | Captive **NVS portal**; Sarathy server fields; mock-to-prod **NVS migration**. |
| UX | Opcode fix for WebSocket text; ignore server listening state during local capture; wake arm after `hello.ok`; tail grace VAD. |

---

## License and references

- Board documentation: [Waveshare ESP32-S3 Audio Board / AI Speaker](https://www.waveshare.com/) (ESP-IDF pin map).
- Protocol spec: `task.md` §6 (frozen baseline; firmware extends behaviour where noted above).
- Wake word approach: ESPHome **micro_wake_word** / microWakeWord streaming models (vendored inference only).

For issues with a specific puck, capture serial logs from `listen.start` through `tts.done` and note `device_id` and backend URL from the portal or NVS.