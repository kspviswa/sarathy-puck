#!/usr/bin/env python3
"""Protocol test without hardware (task.md section 9)."""
from __future__ import annotations

import argparse
import asyncio
import json
import math
import struct
import sys

import websockets


def synth_pcm_16k(duration_s: float = 1.5, freq: float = 200.0) -> bytes:
    sr = 16000
    n = int(sr * duration_s)
    amp = 0.2 * 32767
    buf = bytearray()
    for i in range(n):
        s = int(amp * math.sin(2 * math.pi * freq * i / sr))
        buf.extend(struct.pack("<h", s))
    return bytes(buf)


def chunk_pcm(pcm: bytes, ms: int = 50, sample_rate: int = 16000) -> list[bytes]:
    samples_per = int(sample_rate * ms / 1000)
    bps = samples_per * 2
    return [pcm[i : i + bps] for i in range(0, len(pcm), bps) if pcm[i : i + bps]]


async def run(host: str, port: int, device_id: str, token: str) -> int:
    uri = f"ws://{host}:{port}/satellites/ws?device_id={device_id}&token={token}"
    states: list[str] = []
    audio_rx = 0

    async with websockets.connect(uri) as ws:
        hello = {
            "type": "device.hello",
            "device_id": device_id,
            "fw_version": "0.1.0",
            "capabilities": ["audio.in", "audio.out", "led.ring"],
            "mic_sample_rate": 16000,
        }
        await ws.send(json.dumps(hello))
        pcm = synth_pcm_16k(1.5)
        await ws.send(json.dumps({"type": "listen.start"}))
        for ch in chunk_pcm(pcm):
            await ws.send(ch)
            await asyncio.sleep(0.02)
        await ws.send(json.dumps({"type": "listen.stop"}))

        got_hello_ok = False
        need_states = ["listening", "thinking", "speaking", "idle"]
        deadline = asyncio.get_event_loop().time() + 15.0
        while asyncio.get_event_loop().time() < deadline:
            try:
                msg = await asyncio.wait_for(ws.recv(), timeout=3.0)
            except asyncio.TimeoutError:
                break
            if isinstance(msg, bytes):
                audio_rx += len(msg)
                continue
            obj = json.loads(msg)
            t = obj.get("type")
            if t == "hello.ok":
                got_hello_ok = True
            if t == "state":
                states.append(obj.get("state", ""))

        ok = got_hello_ok
        for s in need_states:
            if s not in states:
                ok = False
        if audio_rx <= 0:
            ok = False

        print(f"hello.ok={got_hello_ok} states={states} audio_rx_bytes={audio_rx}")
        return 0 if ok else 1


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=18792)
    p.add_argument("--device-id", default="sim-001")
    p.add_argument("--token", default="dev-token")
    args = p.parse_args()
    raise SystemExit(asyncio.run(run(args.host, args.port, args.device_id, args.token)))


if __name__ == "__main__":
    main()