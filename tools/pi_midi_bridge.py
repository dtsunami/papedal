#!/usr/bin/env python3
"""~/papedal/tools/pi_midi_bridge.py
Low-latency ALSA USB-MIDI (Akai MPK mini 3) <-> Papilio Pro (/dev/papilio-tty @ 115200) bridge.
Automatically yields /dev/papilio-tty whenever /tmp/papilio-upload.lock exists so 1,000,000-baud
SDRAM sketch uploads via `papilio.py upload` never collide with live MIDI streaming.
"""

from __future__ import annotations

import argparse
import os
import sys
import time
import mido
import serial

SERIAL_DEV = os.environ.get("PAPILIO_TTY", "/dev/papilio-tty")
BAUD = int(os.environ.get("PAPILIO_MIDI_BAUD", "115200"))
MIDI_MATCH = os.environ.get("MIDI_DEVICE_MATCH", "MPK mini")
LOCK_PATH = "/tmp/papilio-upload.lock"


def find_midi_input(match_str: str) -> str | None:
    for name in mido.get_input_names():
        if match_str.lower() in name.lower():
            return name
    return None


def send_test_chord(dev: str, baud: int) -> int:
    if os.path.exists(LOCK_PATH):
        print(f"[papedal-bridge] {LOCK_PATH} exists; aborting test chord.", file=sys.stderr)
        return 1
    print(f"[papedal-bridge] Sending C-minor9 audition arpeggio + filter sweep to {dev} @ {baud}...")
    with serial.Serial(dev, baud, timeout=0.05, write_timeout=0.1) as ser:
        notes = [48, 55, 63]  # C3, G3, Eb4 across 3 SID voices + YM sub layer
        for n in notes:
            ser.write(bytes([0x90, n, 115]))
            ser.flush()
            time.sleep(0.09)
        # Sweep SID filter cutoff via CC 70 (MPK mini K1)
        for cc_val in range(25, 120, 8):
            ser.write(bytes([0xB0, 70, cc_val]))
            ser.flush()
            time.sleep(0.025)
        time.sleep(0.25)
        for n in notes:
            ser.write(bytes([0x80, n, 0]))
            ser.flush()
    print("[papedal-bridge] Audition chord complete!")
    return 0


def run_bridge(dev: str, baud: int, match_str: str, verbose: bool = False) -> int:
    print(f"[papedal-bridge] watching for ALSA MIDI '{match_str}' -> {dev} @ {baud} baud", flush=True)
    yielded_logged = False
    while True:
        if os.path.exists(LOCK_PATH):
            if not yielded_logged:
                print(f"[papedal-bridge] yielded {dev} for firmware upload ({LOCK_PATH})", flush=True)
                yielded_logged = True
            time.sleep(0.15)
            continue
        yielded_logged = False

        port_name = find_midi_input(match_str)
        if not port_name or not os.path.exists(dev):
            time.sleep(0.75)
            continue

        try:
            with serial.Serial(dev, baud, timeout=0.002, write_timeout=0.05) as ser, \
                 mido.open_input(port_name) as midi_in:
                print(f"[papedal-bridge] LIVE: '{port_name}' -> {dev} @ {baud}", flush=True)
                while not os.path.exists(LOCK_PATH):
                    for msg in midi_in.iter_pending():
                        if msg.type not in ("clock", "active_sensing"):
                            raw = bytes(msg.bytes())
                            ser.write(raw)
                            if verbose:
                                print(f"  MIDI -> {msg}", flush=True)
                    if ser.in_waiting:
                        _ = ser.read(ser.in_waiting)
                    time.sleep(0.0005)
        except KeyboardInterrupt:
            print("\n[papedal-bridge] stopped.", flush=True)
            return 0
        except Exception as exc:
            print(f"[papedal-bridge] reconnecting after: {exc}", flush=True)
            time.sleep(0.75)


def main() -> int:
    ap = argparse.ArgumentParser(description="Akai MPK mini <-> Papilio Pro 115200 USB-MIDI Bridge")
    ap.add_argument("--dev", default=SERIAL_DEV, help="Papilio serial port (default: /dev/papilio-tty)")
    ap.add_argument("--baud", type=int, default=BAUD, help="MIDI UART baud rate (default: 115200)")
    ap.add_argument("--match", default=MIDI_MATCH, help="ALSA MIDI input substring (default: 'MPK mini')")
    ap.add_argument("-v", "--verbose", action="store_true", help="Log forwarded MIDI messages")
    ap.add_argument("--test-chord", action="store_true", help="Send a 1-second SID+YM audition chord & filter sweep")
    args = ap.parse_args()

    if args.test_chord:
        return send_test_chord(args.dev, args.baud)
    return run_bridge(args.dev, args.baud, args.match, verbose=args.verbose)


if __name__ == "__main__":
    raise SystemExit(main())