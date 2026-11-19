You are working on a macOS host with a Waveshare ESP32-S3 AI Smart Speaker Development Board attached over USB-C. Your job: install the toolchain, identify the board, back up its vendor firmware, build and flash custom firmware that speaks a fixed WebSocket protocol, and prove it works against a local mock server. Report back with evidence.

Do not skip the backup. Do not claim a test you did not run.

1. Board facts (verify, do not guess)

MCU: ESP32-S3R8 — 16 MB flash, 8 MB octal PSRAM (Kconfig must say Octal; Quad causes a boot loop)
Mic ADC: ES7210, I²C 0x40, dual mic array
Speaker DAC: ES8311, I²C 0x18, plus a power amplifier
I/O expander: TCA9555 (some board signals, including amp enable, are behind it)
RTC: PCF85063
7 × RGB LEDs in a ring; no display; no camera
Buttons: RESET, BOOT, one user button
USB-C: power + flashing. Determine whether it enumerates as native USB-JTAG (/dev/cu.usbmodem*) or a CH343 bridge (/dev/cu.wchusbserial* / usbserial*).
Pin map: take it from Waveshare's official ESP-IDF demo for this exact board (docs.waveshare.com/ESP32-S3-AUDIO-Board/ESP-IDF), not from a generic S3 example. ES7210 and ES8311 share BCLK/LRCLK and only one may be the I²S clock master — get this wrong and you get silence with no error.

2. Install toolchain

xcode-select -p || xcode-select --install        # if missing
brew install cmake ninja dfu-util python@3.11 git
brew install esptool
Then ESP-IDF (use the version your firmware base requires, 5.3+):

mkdir -p ~/esp && cd ~/esp
git clone -b v5.3.2 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32s3
. ./export.sh
idf.py --version
Add . ~/esp/esp-idf/export.sh to your shell profile so later shells work.

3. Discover the device

ls /dev/cu.*
system_profiler SPUSBDataType | grep -A 8 -i -E "CP210|CH34|USB JTAG|Espressif"
Then identify the chip. Send the output of this to the user before flashing anything:

esptool --chip esp32s3 -p <PORT> flash_id
It must report a 16 MB flash and ESP32-S3. If it fails to connect: hold BOOT, tap RESET, release RESET, release BOOT, retry.

4. Backup the vendor firmware — MANDATORY, BEFORE ANY WRITE

esptool --chip esp32s3 -p <PORT> -b 460800 read_flash 0 0x1000000 ~/waveshare-vendor-backup.bin
esptool --chip esp32s3 -p <PORT> -b 460800 verify_flash 0 ~/waveshare-vendor-backup.bin
shasum -a 256 ~/waveshare-vendor-backup.bin
Do not proceed until verify_flash passes. If it fails, re-dump at -b 115200. Report the sha256 and the file size (must be exactly 16777216 bytes).

5. Firmware source

Prefer forking 78/xiaozhi-esp32 — it already contains ES7210/ES8311 drivers, WiFi provisioning, LED states and AEC, and has a board config for this board. Otherwise base on Waveshare's own demo and add networking.

Keep the board/audio/wifi layer. Replace the transport layer — xiaozhi's cloud protocol must go. Compile WakeNet out — we use microWakeWord instead (section 7b).

6. Protocol to implement (frozen — implement exactly)

One WebSocket per device:
ws://<host>:<port>/satellites/ws?device_id=<id>&token=<token>

Text frames = one JSON object, UTF-8. Binary frames = raw PCM, little-endian signed 16-bit, mono; the meaning of a binary frame is set by the most recent JSON announcement.

Device → server
- device.hello — {"type":"device.hello","device_id":"...","fw_version":"0.1.0","capabilities":["audio.in","audio.out","led.ring"],"mic_sample_rate":16000} — first frame after connect
- listen.start — {"type":"listen.start"}
- binary — PCM 16 kHz mono s16le, 20–100 ms per frame, only between listen.start and listen.stop
- listen.stop — {"type":"listen.stop"}
- heartbeat — {"type":"heartbeat"}, every 20 s

Server → device
- hello.ok — {"type":"hello.ok","session_id":"...","stt":{"sample_rate":16000},"tts":{"codec":"pcm_s16le","sample_rate":24000,"channels":1}}
- state — {"type":"state","state":"idle"|"listening"|"thinking"|"speaking"}
- stt.partial — {"type":"stt.partial","text":"..."} (optional)
- stt.final — {"type":"stt.final","text":"..."}
- tts.sentence — {"type":"tts.sentence","seq":1,"text":"...","sample_rate":24000} — announces the PCM that follows
- binary — PCM 24 kHz mono s16le; play immediately, never buffer the whole reply
- tts.sentence_end — {"type":"tts.sentence_end","seq":1}
- tts.done — {"type":"tts.done"}
- error — {"type":"error","code":"...","message":"...","recoverable":true|false}

Firmware rules
- Max utterance 30 s
- Always use the TTS sample rate announced in hello.ok; never hardcode 24000
- Reconnect with backoff 1/2/4/8/16/30 s; never lose the token
- error with recoverable:false → red flash, stop, wait for reboot
- Token and WiFi credentials in NVS, written once at provisioning

7. v1 behaviour

Boot → join 2.4 GHz WiFi → connect → device.hello → expect hello.ok
Idle: ring dim
Wake word <WAKE_MODEL> — the ONLY trigger in v1. No push-to-talk.
On wake → listen.start, ring red, stream mic PCM
End of speech (800 ms of silence) → listen.stop, ring blue
On tts.sentence → ring green, play PCM at the announced rate; dim on tts.done
The user button is wired to nothing in v1. Do not make it a second trigger — one wake source keeps the state machine honest.

Out of scope: display, camera, OTA, BLE provisioning, Opus.

7b. Wake word integration (microWakeWord)

The wake model is microWakeWord, not ESP-SR. These are TFLite Micro models and will not load through esp-sr. WakeNet must stay compiled out.

Files, supplied by the user (names are placeholders — ask for the real ones):

<WAKE_MODEL>.tflite      # INT8 TFLite model
<WAKE_MODEL>.json        # probability_cutoff, sliding_window_size, tensor_arena_size
Implementation:

Add esp-tflite-micro as a component. Vendor the microWakeWord inference code (streaming mel front-end + model runner) into the project as a component. Read the reference implementation in the ESPHome micro_wake_word component — read it as source, do not build with ESPHome.
Embed both files (EMBED_FILES or a dedicated partition).
Read probability_cutoff, sliding_window_size and tensor_arena_size from the .json at runtime. Do not hardcode them — they belong to the model.
Audio in: 16 kHz mono, 40 ms windows advanced 10 ms. Feed from the same I2S read path the rest of the firmware uses. Do not open a second mic channel.
On detection → the wake path → listen.start → stream. Nothing downstream changes.
Keep the trigger behind a single function (wake_triggered()) so the source can be swapped without touching the state machine.
Report: tensor arena bytes actually used, average inference time per window, detection range at 1 m and 3 m, and false triggers over 10 minutes of silence and 10 minutes of conversation.

8. Mock server (write this yourself — do not download)

mock_satellites.py, Python 3, pip install websockets:

listen on 0.0.0.0:18792, path /satellites/ws, reject a wrong token with close code 4401
on device.hello → reply hello.ok
on listen.start → state:listening, collect binary PCM
on listen.stop → write the collected PCM to <device_id>-utterance.wav (16 kHz mono 16-bit), then send state:thinking, stt.final with any text, state:speaking, tts.sentence with a short reply, 1.2 s of a 440 Hz tone at 24 kHz in 100 ms binary chunks, tts.sentence_end, tts.done, state:idle
log every frame it receives, with timestamps
9. Verification — in this order, all three

Protocol test, no hardware. Write sim_device.py: connect, send device.hello, stream 1.5 s of synthetic 16 kHz PCM, send listen.stop, assert it receives hello.ok, the full state sequence, and > 0 bytes of binary audio. Print the byte count; exit 0 on success.
Hardware test. Flash (idf.py -p <PORT> flash), run the mock on the Mac, say the wake word, speak one sentence. Then:
play <device_id>-utterance.wav back — it must contain the user's actual voice. Silence or noise means the ES7210/I²S config is wrong: stop and report.
confirm the board plays the 440 Hz tone out of its speaker. Silence means the ES8311/amp/TCA9555 path is wrong: stop and report.
Reconnect test. Kill the mock, restart it, confirm the device reconnects by itself and a second round trip completes.
10. Report back — this exact list

esptool flash_id output, the serial port name, and whether it is native USB or a CH341/CH343 bridge
backup file size + sha256, and verify_flash result
firmware base repo + commit, ESP-IDF version
the pin map as configured (mic I²S, speaker I²S, LED, amp enable, buttons)
exactly which button(s) the user must press for: normal power-on, and entering download mode if a flash fails — with the physical location if you can tell from the board silkscreen
wake word: which model files you embedded, tensor arena used, inference time per window, and detection / false-trigger results
whether the board can be reached over the network for flashing, or whether USB-C is required (state plainly: first flash is always USB; OTA requires firmware support that v1 does not have)
result of all three tests, with the WAV file kept and its path
full serial log of one successful round trip
anything you had to guess, flagged as a guess
If the speaker is silent or the mic records silence, say so and stop. That is the useful answer.
