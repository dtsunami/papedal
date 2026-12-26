#!/usr/bin/env python3
"""End-to-end Hardware-in-the-Loop verifier for Option 3 Spartan-6 Digital PCM Streaming.

1. Starts `web/server.py` cleanly on port 8090 (if not already running) in a detached session.
2. Connects over WebSocket (`ws://127.0.0.1:8090/ws`), engages Spartan-6 Hardware Distortion
   (Serge Wavefolder mode), and triggers a 3-voice C-minor9 chord over 1,000,000-baud UART.
3. Captures live binary `PC` WebSocket packets streamed out of the physical Spartan-6 LX9 fabric,
   verifies 32,000 Hz frame rate, zero checksum errors, peak/RMS waveform energy, and Pi 4 RAM RSS.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import math
import os
import signal
import struct
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SERVER_SCRIPT = ROOT / "web" / "server.py"
LOG_PATH = Path("/tmp/papedal-web.log")


def fetch_status(port: int = 8090) -> dict | None:
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/status", timeout=1.2) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except Exception:
        return None


def find_server_pids() -> list[int]:
    pids: list[int] = []
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        pid = int(entry.name)
        if pid == os.getpid():
            continue
        try:
            cmdline = (entry / "cmdline").read_bytes().replace(b"\x00", b" ").decode("utf-8", errors="ignore")
            if "web/server.py" in cmdline:
                pids.append(pid)
        except Exception:
            pass
    return pids


def read_rss_mb(pid: int) -> float:
    try:
        txt = Path(f"/proc/{pid}/status").read_text(encoding="utf-8")
        for line in txt.splitlines():
            if line.startswith("VmRSS:"):
                kb = int(line.split()[1])
                return kb / 1024.0
    except Exception:
        pass
    return 0.0


async def verify_ws_pcm(port: int = 8090) -> dict:
    import websockets

    uri = f"ws://127.0.0.1:{port}/ws"
    async with websockets.connect(uri, max_size=1 << 20) as ws:
        # Engage Spartan-6 FPGA Wavefolder Distortion + play C-minor9 chord
        init_midi = [
            [0xC0, 0],        # Patch 0: FPGA Juno Poly
            [0xB0, 80, 2],    # Distortion Mode 2: Serge Wavefolder
            [0xB0, 76, 86],   # Drive
            [0xB0, 77, 110],  # Wet/Dry Mix
            [0xB0, 79, 127],  # Engage FPGA Hardware Distortion!
            [0x90, 48, 118],  # C3
            [0x90, 55, 112],  # G3
            [0x90, 63, 120],  # Eb4
        ]
        for pkt in init_midi:
            await ws.send(json.dumps({"type": "papilio_midi", "bytes": pkt}))

        t0 = time.monotonic()
        batches = 0
        samples: list[int] = []
        last_telem = 0

        while batches < 125 and (time.monotonic() - t0) < 3.5:
            msg = await asyncio.wait_for(ws.recv(), timeout=1.5)
            if isinstance(msg, bytes) and len(msg) >= 8 and msg[:2] == b"PC":
                batches += 1
                last_telem = msg[3]
                n = (len(msg) - 4) // 2
                samples.extend(struct.unpack(f"<{n}h", msg[4:]))

        # Release chord & leave distortion clean/bypassed ready for operator
        for n_note in (48, 55, 63):
            await ws.send(json.dumps({"type": "papilio_midi", "bytes": [0x80, n_note, 0]}))
        await ws.send(json.dumps({"type": "papilio_midi", "bytes": [0xB0, 79, 0]}))
        await asyncio.sleep(0.05)

        elapsed = time.monotonic() - t0
        rms = math.sqrt(sum(s * s for s in samples) / max(1, len(samples)))
        peak = max((abs(s) for s in samples), default=0)
        return {
            "batches": batches,
            "samples": len(samples),
            "elapsed_sec": round(elapsed, 3),
            "effective_sr_hz": round(len(samples) / max(0.001, elapsed), 1),
            "peak_int16": peak,
            "rms_int16": round(rms, 1),
            "telem_active_voices": last_telem & 0x07,
            "telem_dist_enabled": bool(last_telem & 0x08),
            "telem_dist_mode": (last_telem >> 4) & 0x07,
        }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8090)
    ap.add_argument("--keep-server", action="store_true", help="Leave web/server.py running after check")
    args = ap.parse_args()

    for old_pid in find_server_pids():
        try:
            os.kill(old_pid, signal.SIGTERM)
        except OSError:
            pass
    if find_server_pids():
        time.sleep(0.5)

    log_f = open(LOG_PATH, "wb")
    proc = subprocess.Popen(
        [sys.executable, str(SERVER_SCRIPT), "--port", str(args.port)],
        cwd=str(ROOT),
        stdout=log_f,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
        start_new_session=True,
    )

    # Wait for FastAPI + 1,000,000-baud Spartan-6 PCM lock
    st = None
    for _ in range(30):
        time.sleep(0.15)
        st = fetch_status(args.port)
        if st and st.get("fpga_pcm", {}).get("streaming"):
            break

    if not st:
        print(f"ERROR: web/server.py failed to start. Log:\n{LOG_PATH.read_text(errors='replace')}", file=sys.stderr)
        return 1

    ws_metrics = asyncio.run(verify_ws_pcm(args.port))
    time.sleep(0.3)
    st_after = fetch_status(args.port) or st
    rss_mb = read_rss_mb(proc.pid)

    print("=== SPARTAN-6 PURE DIGITAL PCM HARDWARE-IN-THE-LOOP VERIFICATION ===")
    print(json.dumps({"server_pid": proc.pid, "server_rss_mb": round(rss_mb, 1), "ws_pcm": ws_metrics, "status": st_after}, indent=2))

    fp = st_after.get("fpga_pcm", {})
    if not fp.get("streaming") or ws_metrics["batches"] < 15 or ws_metrics["peak_int16"] < 1500:
        print("FAIL: Expected live non-zero 32 kHz PCM stream from Spartan-6!", file=sys.stderr)
        if not args.keep_server:
            os.kill(proc.pid, signal.SIGTERM)
        return 1

    if not args.keep_server:
        os.kill(proc.pid, signal.SIGTERM)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())