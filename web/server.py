#!/usr/bin/env python3
"""Papedal Studio Web DAW, FPGA Digital PCM Streamer & Hardware MIDI Router (`~/papedal/web/server.py`).

Runs on the Raspberry Pi 4 (FastAPI + Uvicorn) with a bounded low-RAM footprint (<35 MB RSS):
  - Option 3 Pure Digital FPGA PCM Stream: Receives lossless 32,000 Hz 16-bit signed PCM frames
    (`[0xA5, 0x5A, seq, telem, 64 x int16_le, sum8]` = 133 bytes) straight out of the Spartan-6 LX9
    over FT2232D Channel B (`/dev/papilio-tty` @ 1,000,000 baud) with zero audio cables and zero
    1-bit PDM noise, forwarding binary PCM blocks (`0x50 0x43`) over WebSocket to the browser DAW.
  - Full-Duplex Hardware MIDI: Polls the physical Akai MPK mini 3 over ALSA USB-MIDI (<1 ms) and
    streams bidirectional MIDI Notes, Pitch Bend, Program Changes, and FPGA Distortion/Filter CCs
    (`CC 70..83`) simultaneously over the same 1,000,000-baud link (or 115,200 baud legacy mode).
  - Automatic Upload Yield: Releases `/dev/papilio-tty` immediately whenever `/tmp/papilio-upload.lock`
    exists so `<1s` SDRAM firmware uploads via `papilio.py upload` never collide.
"""

from __future__ import annotations

import argparse
import asyncio
import collections
import json
import os
import socket
import subprocess
import threading
import time
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Any

import mido
import serial
import uvicorn
from fastapi import FastAPI, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, JSONResponse
from fastapi.staticfiles import StaticFiles

HERE = Path(__file__).resolve().parent
STATIC_DIR = HERE / "static"

SERIAL_DEV = os.environ.get("PAPILIO_TTY", "/dev/papilio-tty")
DEFAULT_BAUD = int(os.environ.get("PAPILIO_MIDI_BAUD", "1000000"))
MIDI_MATCH = os.environ.get("MIDI_DEVICE_MATCH", "MPK mini")
LOCK_PATH = "/tmp/papilio-upload.lock"

# FPGA PCM frame format: [0xA5, 0x5A, seq, telem, 128B PCM (64 x int16_le), sum8] = 133 bytes
PCM_FRAME_BYTES = 133
PCM_PAYLOAD_BYTES = 128
# Batch 4 frames (256 samples = 8.0 ms @ 32 kHz) per WebSocket binary message to keep CPU & RAM tiny
PCM_BATCH_FRAMES = 4
WS_BIN_MAGIC = b"PC"  # [0x50, 0x43, sr_khz, last_telem, 512 bytes int16_le] = 516 bytes


def detect_lan_ips() -> list[str]:
    ips: list[str] = []
    try:
        out = subprocess.check_output(["ip", "-4", "-br", "addr"], text=True, timeout=2)
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[0] != "lo":
                ip = parts[2].split("/")[0]
                if ip and ip not in ips:
                    ips.append(ip)
    except Exception:
        pass
    if not ips:
        try:
            ips.append(socket.gethostbyname(socket.gethostname()))
        except Exception:
            pass
    return ips


def ensure_self_signed_tls(cert_dir: Path, ips: list[str], hostname: str) -> tuple[Path, Path] | None:
    """Auto-generate a SAN-enabled TLS cert so LAN browsers get a Secure Context (HTTPS :8443)
    for `navigator.mediaDevices.getUserMedia` (Saffire 6 / Guitar Line-In) and `AudioWorklet`."""
    cert_dir.mkdir(parents=True, exist_ok=True)
    cert_path = cert_dir / "papedal-cert.pem"
    key_path = cert_dir / "papedal-key.pem"
    if cert_path.is_file() and key_path.is_file():
        return cert_path, key_path

    san_entries = ["DNS:localhost", f"DNS:{hostname}", f"DNS:{hostname}.local", "IP:127.0.0.1"]
    for ip in ips:
        entry = f"IP:{ip}"
        if entry not in san_entries:
            san_entries.append(entry)
    san_str = ",".join(san_entries)

    try:
        subprocess.run(
            [
                "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                "-keyout", str(key_path),
                "-out", str(cert_path),
                "-days", "3650",
                "-subj", f"/CN={hostname}.local/O=Papedal Studio",
                "-addext", f"subjectAltName={san_str}",
            ],
            check=True,
            capture_output=True,
            timeout=10,
        )
        os.chmod(key_path, 0o600)
        return cert_path, key_path
    except Exception:
        return None


class MidiRouterState:
    def __init__(self) -> None:
        self.loop: asyncio.AbstractEventLoop | None = None
        self.clients: set[WebSocket] = set()
        self.pcm_clients: set[WebSocket] = set()
        self.stop_event = threading.Event()
        self.serial_lock = threading.Lock()
        self.ser: serial.Serial | None = None

        self.papilio_baud: int = DEFAULT_BAUD
        self.https_port: int = 8443
        self.https_enabled: bool = False
        self.reopen_requested: bool = False

        self.mpk_port_name: str | None = None
        self.mpk_connected: bool = False
        self.papilio_connected: bool = False
        self.hardware_mirror: bool = True
        self.upload_locked: bool = False
        self.midi_rx_count: int = 0
        self.last_midi_ts: float = 0.0

        # FPGA Digital PCM Stream Telemetry (bounded primitives only — zero RAM growth)
        self.fpga_last_frame_mono: float = 0.0
        self.fpga_frames_total: int = 0
        self.fpga_frames_fps: float = 0.0
        self.fpga_seq_drops: int = 0
        self.fpga_crc_errors: int = 0
        self.fpga_last_seq: int | None = None
        self.fpga_telem: int = 0
        self._pcm_queue: collections.deque[bytes] = collections.deque(maxlen=24)
        self._pcm_draining: bool = False

    def status_dict(self) -> dict[str, Any]:
        streaming = (time.monotonic() - self.fpga_last_frame_mono) < 0.65 and self.fpga_last_frame_mono > 0.0
        t = self.fpga_telem
        return {
            "mpk_connected": self.mpk_connected,
            "mpk_port": self.mpk_port_name,
            "papilio_connected": self.papilio_connected,
            "papilio_tty": SERIAL_DEV,
            "papilio_baud": self.papilio_baud,
            "hardware_mirror": self.hardware_mirror,
            "upload_locked": os.path.exists(LOCK_PATH),
            "midi_rx_count": self.midi_rx_count,
            "ws_clients": len(self.clients),
            "lan_ips": detect_lan_ips(),
            "hostname": socket.gethostname(),
            "https_port": self.https_port if self.https_enabled else None,
            "fpga_pcm": {
                "streaming": streaming,
                "sample_rate": 32000 if self.fpga_frames_fps > 400 else 20000,
                "fps": round(self.fpga_frames_fps, 1) if streaming else 0.0,
                "frames_total": self.fpga_frames_total,
                "seq_drops": self.fpga_seq_drops,
                "crc_errors": self.fpga_crc_errors,
                "active_voices": t & 0x07,
                "dist_enabled": bool(t & 0x08),
                "dist_mode": (t >> 4) & 0x07,
                "peak": bool(t & 0x80),
            },
        }

    def set_baud(self, new_baud: int) -> None:
        if new_baud not in (115200, 500000, 1000000, 2000000):
            return
        if new_baud != self.papilio_baud:
            self.papilio_baud = new_baud
            self.reopen_requested = True

    def write_papilio_bytes(self, raw: bytes) -> None:
        if not self.hardware_mirror or os.path.exists(LOCK_PATH):
            return
        with self.serial_lock:
            if self.ser is not None and self.ser.is_open:
                try:
                    self.ser.write(raw)
                except Exception:
                    try:
                        self.ser.close()
                    except Exception:
                        pass
                    self.ser = None
                    self.papilio_connected = False

    def broadcast_from_thread(self, payload: dict[str, Any]) -> None:
        loop = self.loop
        if loop is None or not self.clients:
            return
        text = json.dumps(payload, separators=(",", ":"))
        asyncio.run_coroutine_threadsafe(self._broadcast_async(text), loop)

    def broadcast_pcm_from_thread(self, packet: bytes) -> None:
        """Bounded-memory binary PCM queue (maxlen=24 -> <=12 KB cap, zero USB burst loss)."""
        loop = self.loop
        if loop is None or not self.pcm_clients:
            return
        self._pcm_queue.append(packet)
        if not self._pcm_draining:
            self._pcm_draining = True
            asyncio.run_coroutine_threadsafe(self._drain_pcm_queue_async(), loop)

    async def _drain_pcm_queue_async(self) -> None:
        try:
            while self._pcm_queue:
                packet = self._pcm_queue.popleft()
                dead: list[WebSocket] = []
                for ws in list(self.pcm_clients):
                    try:
                        await ws.send_bytes(packet)
                    except Exception:
                        dead.append(ws)
                for ws in dead:
                    self.pcm_clients.discard(ws)
                    self.clients.discard(ws)
        finally:
            self._pcm_draining = False

    async def _broadcast_async(self, text: str, exclude: WebSocket | None = None) -> None:
        dead: list[WebSocket] = []
        for ws in list(self.clients):
            if ws is exclude:
                continue
            try:
                await ws.send_text(text)
            except Exception:
                dead.append(ws)
        for ws in dead:
            self.clients.discard(ws)
            self.pcm_clients.discard(ws)


state = MidiRouterState()


def find_midi_input(match_str: str) -> str | None:
    try:
        for name in mido.get_input_names():
            if match_str.lower() in name.lower():
                return name
    except Exception:
        pass
    return None


def hardware_worker() -> None:
    """Real-time thread polling ALSA USB-MIDI (`MPK mini 3`) & streaming 32 kHz FPGA PCM from `/dev/papilio-tty`."""
    midi_in = None
    last_status_push = 0.0
    rx_buf = bytearray()
    pcm_batch = bytearray(4 + PCM_PAYLOAD_BYTES * PCM_BATCH_FRAMES)
    pcm_batch[0:2] = WS_BIN_MAGIC
    batch_count = 0

    fps_window_start = time.monotonic()
    fps_window_frames = 0

    while not state.stop_event.is_set():
        locked = os.path.exists(LOCK_PATH)
        state.upload_locked = locked

        # 1. Manage Papilio Serial Port (yield immediately if /tmp/papilio-upload.lock exists)
        if locked or state.reopen_requested:
            with state.serial_lock:
                if state.ser is not None:
                    try:
                        state.ser.close()
                    except Exception:
                        pass
                    state.ser = None
                    state.papilio_connected = False
                state.reopen_requested = False
            rx_buf.clear()
            batch_count = 0
            state.fpga_last_seq = None

        if not locked:
            serial_chunk = b""
            with state.serial_lock:
                if state.ser is None and os.path.exists(SERIAL_DEV):
                    try:
                        # Prevent Linux ftdi_sio DTR assertion on open() from resetting volatile SDRAM sketches
                        ser_obj = serial.Serial()
                        ser_obj.port = SERIAL_DEV
                        ser_obj.baudrate = state.papilio_baud
                        ser_obj.timeout = 0
                        ser_obj.write_timeout = 0.03
                        ser_obj.dtr = False
                        ser_obj.rts = False
                        ser_obj.open()
                        state.ser = ser_obj
                        state.papilio_connected = True
                        rx_buf.clear()
                        state.fpga_last_seq = None
                    except Exception:
                        state.ser = None
                        state.papilio_connected = False
                elif state.ser is not None:
                    try:
                        waiting = state.ser.in_waiting
                        if waiting > 0:
                            # Cap single read to 8 KB so rx_buf never grows unbounded
                            serial_chunk = state.ser.read(min(waiting, 8192))
                    except Exception:
                        try:
                            state.ser.close()
                        except Exception:
                            pass
                        state.ser = None
                        state.papilio_connected = False

            # 2. Decode lossless 133-byte Spartan-6 PCM packets outside serial_lock
            if serial_chunk:
                rx_buf.extend(serial_chunk)
                if len(rx_buf) > 16384:
                    del rx_buf[:-2048]

                idx = 0
                buflen = len(rx_buf)
                while buflen - idx >= PCM_FRAME_BYTES:
                    if rx_buf[idx] != 0xA5 or rx_buf[idx + 1] != 0x5A:
                        # Fast scan to next 0xA5 sync marker
                        nxt = rx_buf.find(0xA5, idx + 1)
                        if nxt < 0:
                            idx = buflen
                            break
                        idx = nxt
                        continue

                    seq = rx_buf[idx + 2]
                    telem = rx_buf[idx + 3]
                    chk_calc = sum(rx_buf[idx + 2 : idx + 132]) & 0xFF
                    chk_wire = rx_buf[idx + 132]

                    if chk_calc != chk_wire:
                        state.fpga_crc_errors += 1
                        idx += 2
                        continue

                    # Valid 64-sample 16-bit FPGA PCM frame!
                    if state.fpga_last_seq is not None:
                        expected = (state.fpga_last_seq + 1) & 0xFF
                        if seq != expected:
                            gap = (seq - expected) & 0xFF
                            if gap < 64:
                                state.fpga_seq_drops += gap
                    state.fpga_last_seq = seq
                    state.fpga_telem = telem
                    state.fpga_frames_total += 1
                    state.fpga_last_frame_mono = time.monotonic()
                    fps_window_frames += 1

                    dst_off = 4 + batch_count * PCM_PAYLOAD_BYTES
                    pcm_batch[dst_off : dst_off + PCM_PAYLOAD_BYTES] = rx_buf[idx + 4 : idx + 132]
                    batch_count += 1

                    if batch_count >= PCM_BATCH_FRAMES:
                        pcm_batch[2] = 32 if state.fpga_frames_fps > 400 else 20
                        pcm_batch[3] = telem
                        if state.pcm_clients:
                            state.broadcast_pcm_from_thread(bytes(pcm_batch))
                        batch_count = 0

                    idx += PCM_FRAME_BYTES

                if idx > 0:
                    del rx_buf[:idx]

        # 3. Manage Akai MPK mini ALSA MIDI input
        if midi_in is None:
            port_name = find_midi_input(MIDI_MATCH)
            if port_name:
                try:
                    midi_in = mido.open_input(port_name)
                    state.mpk_port_name = port_name
                    state.mpk_connected = True
                    state.broadcast_from_thread({"type": "status", "status": state.status_dict()})
                except Exception:
                    midi_in = None
                    state.mpk_connected = False

        # 4. Drain pending ALSA MIDI packets with sub-millisecond poll
        if midi_in is not None:
            try:
                for msg in midi_in.iter_pending():
                    if msg.type in ("clock", "active_sensing"):
                        continue
                    raw_list = msg.bytes()
                    raw_bytes = bytes(raw_list)
                    state.midi_rx_count += 1
                    state.last_midi_ts = time.time()

                    state.broadcast_from_thread(
                        {
                            "type": "midi",
                            "src": "mpk",
                            "mtype": msg.type,
                            "bytes": raw_list,
                            "ch": getattr(msg, "channel", 0) + 1,
                        }
                    )

                    if state.hardware_mirror and not locked:
                        state.write_papilio_bytes(raw_bytes)
            except Exception:
                try:
                    midi_in.close()
                except Exception:
                    pass
                midi_in = None
                state.mpk_connected = False
                state.mpk_port_name = None
                state.broadcast_from_thread({"type": "status", "status": state.status_dict()})

        now = time.monotonic()
        elapsed_fps = now - fps_window_start
        if elapsed_fps >= 1.0:
            state.fpga_frames_fps = fps_window_frames / elapsed_fps
            fps_window_frames = 0
            fps_window_start = now

        if now - last_status_push >= 2.0:
            last_status_push = now
            state.broadcast_from_thread({"type": "status", "status": state.status_dict()})

        time.sleep(0.0006 if (midi_in is not None or state.papilio_connected) else 0.3)

    # Cleanup on shutdown
    if midi_in is not None:
        try:
            midi_in.close()
        except Exception:
            pass
    with state.serial_lock:
        if state.ser is not None:
            try:
                state.ser.close()
            except Exception:
                pass
            state.ser = None


@asynccontextmanager
async def lifespan(app: FastAPI):
    if state.loop is not None:
        # Secondary listener (HTTPS) sharing the same process & state — don't spawn a second worker thread
        yield
        return
    state.loop = asyncio.get_running_loop()
    state.stop_event.clear()
    worker = threading.Thread(target=hardware_worker, name="papedal-fpga-pcm-worker", daemon=True)
    worker.start()
    ips = detect_lan_ips()
    host_mdns = socket.gethostname()
    print("==================================================================", flush=True)
    print("  PAPEDAL STUDIO DAW + PURE FPGA DIGITAL PCM STREAMER LIVE", flush=True)
    print(f"  -> Papilio Port : {SERIAL_DEV} @ {state.papilio_baud:,} baud", flush=True)
    scheme_http = "http"
    scheme_https = "https"
    for ip in ips:
        print(f"  -> HTTP LAN URL : {scheme_http}://{ip}:8090", flush=True)
        if state.https_enabled:
            print(f"  -> HTTPS Guitar : {scheme_https}://{ip}:{state.https_port}  (Secure Context for Saffire 6 / Line-In!)", flush=True)
    if state.https_enabled:
        print(f"  -> mDNS HTTPS   : {scheme_https}://{host_mdns}.local:{state.https_port}", flush=True)
    else:
        print(f"  -> mDNS HTTP    : {scheme_http}://{host_mdns}.local:8090", flush=True)
    print("==================================================================", flush=True)
    try:
        yield
    finally:
        state.stop_event.set()
        worker.join(timeout=1.5)
        state.loop = None


app = FastAPI(title="Papedal Studio DAW & Pure FPGA PCM Streamer", lifespan=lifespan)
app.mount("/static", StaticFiles(directory=str(STATIC_DIR)), name="static")


@app.get("/")
async def index() -> FileResponse:
    return FileResponse(STATIC_DIR / "index.html")


@app.get("/favicon.ico", include_in_schema=False)
@app.get("/favicon.svg", include_in_schema=False)
async def favicon() -> FileResponse:
    return FileResponse(STATIC_DIR / "favicon.svg", media_type="image/svg+xml")


@app.get("/api/status")
async def api_status() -> JSONResponse:
    return JSONResponse(state.status_dict())


@app.post("/api/hardware-mirror")
async def api_set_mirror(body: dict[str, Any]) -> JSONResponse:
    enabled = bool(body.get("enabled", True))
    state.hardware_mirror = enabled
    if not enabled:
        with state.serial_lock:
            if state.ser is not None and state.ser.is_open:
                try:
                    state.ser.write(bytes([0xB0, 123, 0]))
                except Exception:
                    pass
    st = state.status_dict()
    await state._broadcast_async(json.dumps({"type": "status", "status": st}))
    return JSONResponse(st)


@app.post("/api/papilio/baud")
async def api_set_baud(body: dict[str, Any]) -> JSONResponse:
    baud = int(body.get("baud", 1000000))
    state.set_baud(baud)
    await asyncio.sleep(0.05)
    st = state.status_dict()
    await state._broadcast_async(json.dumps({"type": "status", "status": st}))
    return JSONResponse(st)


@app.post("/api/papilio/panic")
async def api_panic() -> JSONResponse:
    state.write_papilio_bytes(bytes([0xB0, 123, 0]))
    return JSONResponse({"ok": True})


@app.websocket("/ws")
async def websocket_endpoint(ws: WebSocket) -> None:
    await ws.accept()
    state.clients.add(ws)
    state.pcm_clients.add(ws)
    try:
        await ws.send_text(json.dumps({"type": "status", "status": state.status_dict()}))
        while True:
            raw_text = await ws.receive_text()
            try:
                msg = json.loads(raw_text)
            except Exception:
                continue

            mtype = msg.get("type")
            if mtype == "papilio_midi":
                arr = msg.get("bytes")
                if isinstance(arr, list) and 1 <= len(arr) <= 12:
                    b = bytes(int(x) & 0xFF for x in arr)
                    state.write_papilio_bytes(b)
            elif mtype == "set_mirror":
                state.hardware_mirror = bool(msg.get("enabled", True))
                await state._broadcast_async(json.dumps({"type": "status", "status": state.status_dict()}))
            elif mtype == "set_pcm_stream":
                want = bool(msg.get("enabled", True))
                if want:
                    state.pcm_clients.add(ws)
                else:
                    state.pcm_clients.discard(ws)
            elif mtype == "set_baud":
                state.set_baud(int(msg.get("baud", 1000000)))
                await asyncio.sleep(0.03)
                await state._broadcast_async(json.dumps({"type": "status", "status": state.status_dict()}))
            elif mtype == "ping":
                await ws.send_text(json.dumps({"type": "pong", "t": msg.get("t")}))
    except (WebSocketDisconnect, RuntimeError, Exception):
        pass
    finally:
        state.clients.discard(ws)
        state.pcm_clients.discard(ws)


async def _serve_dual_http_https(
    host: str,
    http_port: int,
    https_port: int,
    cert_pair: tuple[Path, Path] | None,
) -> None:
    http_cfg = uvicorn.Config(app, host=host, port=http_port, log_level="warning")
    http_srv = uvicorn.Server(http_cfg)
    if cert_pair is not None and https_port > 0:
        cert_path, key_path = cert_pair
        https_cfg = uvicorn.Config(
            app,
            host=host,
            port=https_port,
            ssl_certfile=str(cert_path),
            ssl_keyfile=str(key_path),
            log_level="warning",
        )
        https_srv = uvicorn.Server(https_cfg)
        await asyncio.gather(http_srv.serve(), https_srv.serve())
    else:
        await http_srv.serve()


def main() -> int:
    ap = argparse.ArgumentParser(description="Papedal Studio FastAPI Web DAW & FPGA Digital PCM Server")
    ap.add_argument("--host", default="0.0.0.0", help="Bind host (default: 0.0.0.0)")
    ap.add_argument("--port", type=int, default=8090, help="HTTP port (default: 8090)")
    ap.add_argument("--https-port", type=int, default=8443, help="HTTPS port for browser Guitar/Line-In (default: 8443)")
    ap.add_argument("--baud", type=int, default=DEFAULT_BAUD, help="Papilio UART baud (default: 1000000 for FPGA PCM)")
    args = ap.parse_args()
    state.papilio_baud = args.baud
    state.https_port = args.https_port

    cert_dir = HERE.parent / ".certs"
    cert_pair = ensure_self_signed_tls(cert_dir, detect_lan_ips(), socket.gethostname()) if args.https_port > 0 else None
    state.https_enabled = cert_pair is not None

    asyncio.run(_serve_dual_http_https(args.host, args.port, args.https_port, cert_pair))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())