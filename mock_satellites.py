#!/usr/bin/env python3
"""Mock satellites WebSocket server (task.md section 8)."""
from __future__ import annotations

import asyncio
import json
import logging
import math
import struct
import wave
from datetime import datetime, timezone
from pathlib import Path
from urllib.parse import parse_qs, urlparse

import websockets
from websockets.server import WebSocketServerProtocol

HOST = "0.0.0.0"
PORT = 18792
PATH = "/satellites/ws"
VALID_TOKEN = "dev-token"
OUT_DIR = Path(__file__).resolve().parent / "backups" / "mock_out"
OUT_DIR.mkdir(parents=True, exist_ok=True)

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s %(levelname)s %(message)s",
    datefmt="%H:%M:%S",
)
log = logging.getLogger("mock_satellites")


def ts() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"


def log_frame(direction: str, kind: str, detail: str) -> None:
    log.info("[%s] %s %s %s", ts(), direction, kind, detail)


def pcm_tone_s16le(sample_rate: int, duration_s: float, freq_hz: float = 440.0) -> bytes:
    n = int(sample_rate * duration_s)
    amp = 0.25 * 32767
    out = bytearray()
    for i in range(n):
        t = i / sample_rate
        sample = int(amp * math.sin(2.0 * math.pi * freq_hz * t))
        out.extend(struct.pack("<h", sample))
    return bytes(out)


def write_wav(path: Path, pcm: bytes, sample_rate: int) -> None:
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)


async def handle_client(ws: WebSocketServerProtocol) -> None:
    parsed = urlparse(ws.request.path if hasattr(ws, "request") else ws.path)  # type: ignore[attr-defined]
    if parsed.path != PATH:
        await ws.close(1008, "invalid path")
        return
    qs = parse_qs(parsed.query)
    device_id = (qs.get("device_id") or ["unknown"])[0]
    token = (qs.get("token") or [""])[0]
    if token != VALID_TOKEN:
        log_frame("server", "close", f"4401 bad token device_id={device_id}")
        await ws.close(4401, "unauthorized")
        return

    tts_rate = 24000
    session_id = "mock-session-1"
    utterance = bytearray()
    listening = False

    async for message in ws:
        if isinstance(message, bytes):
            log_frame("rx", "binary", f"len={len(message)} device_id={device_id}")
            if listening:
                utterance.extend(message)
            continue

        log_frame("rx", "text", message)
        try:
            obj = json.loads(message)
        except json.JSONDecodeError:
            continue
        msg_type = obj.get("type")

        if msg_type == "device.hello":
            reply = {
                "type": "hello.ok",
                "session_id": session_id,
                "stt": {"sample_rate": 16000},
                "tts": {"codec": "pcm_s16le", "sample_rate": tts_rate, "channels": 1},
            }
            tts_rate = int(reply["tts"]["sample_rate"])
            payload = json.dumps(reply)
            log_frame("tx", "text", payload)
            await ws.send(payload)

        elif msg_type == "heartbeat":
            pass

        elif msg_type == "listen.start":
            listening = True
            utterance.clear()
            st = json.dumps({"type": "state", "state": "listening"})
            log_frame("tx", "text", st)
            await ws.send(st)

        elif msg_type == "listen.stop":
            listening = False
            wav_path = OUT_DIR / f"{device_id}-utterance.wav"
            write_wav(wav_path, bytes(utterance), 16000)
            log.info("Wrote %s (%d bytes PCM)", wav_path, len(utterance))

            for st in ("thinking",):
                payload = json.dumps({"type": "state", "state": st})
                log_frame("tx", "text", payload)
                await ws.send(payload)

            stt = json.dumps({"type": "stt.final", "text": "mock transcript"})
            log_frame("tx", "text", stt)
            await ws.send(stt)

            spk = json.dumps({"type": "state", "state": "speaking"})
            log_frame("tx", "text", spk)
            await ws.send(spk)

            tts_sent = json.dumps(
                {
                    "type": "tts.sentence",
                    "seq": 1,
                    "text": "Pipeline OK",
                    "sample_rate": tts_rate,
                }
            )
            log_frame("tx", "text", tts_sent)
            await ws.send(tts_sent)

            tone = pcm_tone_s16le(tts_rate, 1.2, 440.0)
            chunk_samples = int(tts_rate * 0.1)
            chunk_bytes = chunk_samples * 2
            for off in range(0, len(tone), chunk_bytes):
                chunk = tone[off : off + chunk_bytes]
                log_frame("tx", "binary", f"len={len(chunk)}")
                await ws.send(chunk)

            end = json.dumps({"type": "tts.sentence_end", "seq": 1})
            log_frame("tx", "text", end)
            await ws.send(end)
            done = json.dumps({"type": "tts.done"})
            log_frame("tx", "text", done)
            await ws.send(done)
            idle = json.dumps({"type": "state", "state": "idle"})
            log_frame("tx", "text", idle)
            await ws.send(idle)

        else:
            log_frame("rx", "ignored", msg_type or "?")


async def main() -> None:
    log.info("Listening on ws://%s:%d%s", HOST, PORT, PATH)
    async with websockets.serve(handle_client, HOST, PORT, ping_interval=None):
        await asyncio.Future()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass