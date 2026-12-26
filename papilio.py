#!/usr/bin/env python3
"""Papilio Pro LX9 + RetroCade MegaWing CLI for Raspberry Pi 4 + Baffle Modal (`~/papedal/papilio.py`).

Linux / Pi 4 counterpart to `papilio.ps1`:
  - Offloads ZPUino 2.0 C/C++ sketch compilation to Modal x86_64 (`tools/modal_papilio_build.py`).
  - Flashes FPGA bitstreams locally over FT2232D Channel A via `openFPGALoader -c ft2232`.
  - Uploads compiled `.bin` firmware into Papilio Pro 8 MB SDRAM (`< 1 sec` @ 1,000,000 baud)
    via native arm64 `zpuinoprogrammer` over `/dev/papilio-tty`, coordinating `/tmp/papilio-upload.lock`
    so `pi_midi_bridge.py` yields the serial port automatically with zero collisions.
"""

from __future__ import annotations

import argparse
import base64
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
DESIGNLAB_DIR = ROOT / "DesignLab"
MODAL_SCRIPT = ROOT / "tools" / "modal_papilio_build.py"
LOCK_PATH = Path("/tmp/papilio-upload.lock")
DEFAULT_TTY = "/dev/papilio-tty"


def info(msg: str) -> None:
    print(f"\033[36m==> {msg}\033[0m", flush=True)


def ok(msg: str) -> None:
    print(f"\033[32m  [OK] {msg}\033[0m", flush=True)


def warn(msg: str) -> None:
    print(f"\033[33m  [!] {msg}\033[0m", flush=True)


def resolve_modal_python() -> str:
    candidates = [
        Path.home() / "baffle" / ".venv" / "bin" / "python",
        ROOT / ".venv" / "bin" / "python",
    ]
    for c in candidates:
        if c.is_file():
            return str(c)
    return sys.executable


def resolve_zpuinoprogrammer() -> str:
    for p in [
        shutil.which("zpuinoprogrammer"),
        str(Path.home() / ".local" / "bin" / "zpuinoprogrammer"),
        str(ROOT / "tools" / "bin" / "zpuinoprogrammer"),
        "/usr/local/bin/zpuinoprogrammer",
    ]:
        if p and Path(p).is_file():
            return p
    raise RuntimeError("zpuinoprogrammer binary not found in PATH or ~/.local/bin")


def check_modal_auth(py_bin: str) -> tuple[bool, str]:
    proc = subprocess.run(
        [py_bin, "-W", "ignore", "-m", "modal", "token", "info"],
        capture_output=True,
        text=True,
        check=False,
    )
    out = (proc.stdout or proc.stderr or "").strip()
    return proc.returncode == 0, out


class UploadLock:
    """Acquires `/tmp/papilio-upload.lock` so `pi_midi_bridge.py` releases `/dev/papilio-tty`."""

    def __enter__(self) -> "UploadLock":
        LOCK_PATH.write_text(f"{os.getpid()}\n", encoding="utf-8")
        time.sleep(0.25)
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        try:
            LOCK_PATH.unlink(missing_ok=True)
        except OSError:
            pass


def generate_ino_cpp(sketch_name: str, ino_files: list[Path]) -> str:
    raw_ino = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in ino_files)
    stripped = re.sub(r"(?s)/\*.*?\*/", "", raw_ino)
    stripped = re.sub(r"(?m)//.*$", "", stripped)
    fn_matches = re.finditer(
        r"(?m)^([A-Za-z_][\w\s\*&]+?)\s+([A-Za-z_]\w*)\s*\(([^;\)]*)\)\s*\{",
        stripped,
    )
    protos: list[str] = []
    seen: set[str] = set()
    skip_names = {"setup", "loop", "if", "for", "while", "switch", "catch"}
    for m in fn_matches:
        ret, name, args = m.group(1).strip(), m.group(2).strip(), m.group(3).strip()
        if name not in skip_names and not re.search(r"\b(class|struct|enum|namespace)\b", ret):
            proto = f"{ret} {name}({args});"
            if proto not in seen:
                seen.add(proto)
                protos.append(proto)
    proto_block = "\n".join(protos)
    inc_all = list(re.finditer(r'(?m)^\s*#include\s*[<"][^>"]+[>"].*$', raw_ino))
    if inc_all and proto_block:
        split_pos = inc_all[-1].end()
        return "#include <Arduino.h>\n" + raw_ino[:split_pos] + "\n" + proto_block + "\n" + raw_ino[split_pos:]
    return f"#include <Arduino.h>\n{proto_block}\n{raw_ino}"


def discover_libraries(scan_texts: list[str], core_dir: Path, sketch_dir: Path) -> dict[str, Path]:
    """Auto-discover included ZPUino & RetroCade libraries (ZPUino overrides generic AVR libs)."""
    lib_roots = [
        p
        for p in [
            DESIGNLAB_DIR / "hardware" / "zpuino" / "zpu20" / "libraries",
            DESIGNLAB_DIR / "hardware" / "zpuino" / "libraries",
            DESIGNLAB_DIR / "DesignLab_Examples" / "libraries",
            DESIGNLAB_DIR / "libraries",
        ]
        if p.is_dir()
    ]

    inc_re = re.compile(r'(?m)^\s*#include\s*[<"]([^>"]+\.h)[>"]')
    queue: list[str] = []
    for txt in scan_texts:
        for m in inc_re.finditer(txt):
            queue.append(Path(m.group(1)).name)

    core_headers_lower = {p.name.lower() for p in core_dir.iterdir() if p.is_file()}
    sketch_headers_lower = {p.name.lower() for p in sketch_dir.iterdir() if p.is_file()}

    selected: dict[str, Path] = {}
    visited_headers: set[str] = set()

    while queue:
        hdr = queue.pop(0)
        hdr_low = hdr.lower()
        if hdr_low in visited_headers:
            continue
        visited_headers.add(hdr_low)
        if hdr_low in core_headers_lower or hdr_low in sketch_headers_lower:
            continue

        found_dir: Path | None = None
        for lr in lib_roots:
            for cand in sorted(p for p in lr.iterdir() if p.is_dir()):
                files_low = {f.name.lower(): f for f in cand.iterdir() if f.is_file()}
                if hdr_low in files_low:
                    found_dir = cand
                    break
                src_sub = cand / "src"
                if src_sub.is_dir():
                    src_low = {f.name.lower(): f for f in src_sub.iterdir() if f.is_file()}
                    if hdr_low in src_low:
                        found_dir = src_sub
                        break
            if found_dir:
                break

        if found_dir and found_dir.name not in selected:
            selected[found_dir.name] = found_dir
            for lf in found_dir.iterdir():
                if lf.is_file() and lf.suffix in (".h", ".hpp", ".c", ".cpp"):
                    lt = lf.read_text(encoding="utf-8", errors="replace")
                    for m in inc_re.finditer(lt):
                        queue.append(Path(m.group(1)).name)

    return selected


def clean_cli_path(raw: str) -> str:
    # Strip stray terminal bracketed-paste escape tails (e.g. \x1b[200~ / \x1b[201~)
    cleaned = re.sub(r"\x1b\[20[01]~|\[20[01]~", "", raw).strip()
    return cleaned


def build_sketch_via_modal(sketch_target: str, rebuild_core: bool = False) -> Path:
    sketch_target = clean_cli_path(sketch_target)
    target = Path(sketch_target).resolve()
    sketch_dir = target.parent if target.is_file() else target
    if not sketch_dir.is_dir():
        raise RuntimeError(f"Sketch folder not found: {sketch_target}")

    sketch_name = sketch_dir.name
    core_dir = DESIGNLAB_DIR / "hardware" / "zpuino" / "zpu20" / "cores" / "zpuino"
    zpu_tarball = DESIGNLAB_DIR / "build" / "linux" / "zpu_tools_linux64.tar.bz2"
    if not (core_dir / "Arduino.h").is_file():
        raise RuntimeError(f"ZPUino 2.0 core not found at {core_dir}")

    py_bin = resolve_modal_python()
    authed, auth_detail = check_modal_auth(py_bin)
    if not authed:
        raise RuntimeError(
            "Modal token is not configured on this Pi 4 yet.\n"
            "  Run once:\n"
            "    modal token set --token-id <ak-...> --token-secret <as-...>\n"
            f"  (Detail: {auth_detail})"
        )

    ino_files = sorted(sketch_dir.glob("*.ino"))
    cpp_files = sorted(p for p in sketch_dir.iterdir() if p.is_file() and p.suffix in (".c", ".cpp", ".S", ".s"))
    hdr_files = sorted(p for p in sketch_dir.iterdir() if p.is_file() and p.suffix in (".h", ".hpp"))

    scan_texts = [p.read_text(encoding="utf-8", errors="replace") for p in (*ino_files, *cpp_files, *hdr_files)]
    selected_libs = discover_libraries(scan_texts, core_dir, sketch_dir)

    info(f"Packaging '{sketch_name}' + {len(selected_libs)} ZPUino libs ({', '.join(selected_libs.keys()) or 'none'}) for Modal x86_64...")

    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:gz") as tf:
        # Add ZPUino 2.0 core
        for cf in core_dir.iterdir():
            if cf.is_file():
                tf.add(cf, arcname=f"core/{cf.name}")

        # Add matched libraries (+ case-insensitive header aliases for Linux gcc!)
        for lib_name, ld in selected_libs.items():
            existing_names = {f.name for f in ld.iterdir() if f.is_file()}
            for lf in ld.iterdir():
                if lf.is_file() and lf.suffix in (".h", ".hpp", ".c", ".cpp", ".S", ".s"):
                    tf.add(lf, arcname=f"libs/{lib_name}/{lf.name}")
                    # RetroCade sketches sometimes include "ymplayer.h" vs "YMPlayer.h" on Windows
                    low_name = lf.name.lower()
                    if lf.suffix in (".h", ".hpp") and low_name not in existing_names:
                        tf.add(lf, arcname=f"libs/{lib_name}/{low_name}")
            util_dir = ld / "utility"
            if util_dir.is_dir():
                for uf in util_dir.iterdir():
                    if uf.is_file() and uf.suffix in (".h", ".hpp", ".c", ".cpp", ".S", ".s"):
                        tf.add(uf, arcname=f"libs/{lib_name}/utility/{uf.name}")

        # Add sketch files
        if ino_files:
            gen_cpp = generate_ino_cpp(sketch_name, ino_files).encode("utf-8")
            ti = tarfile.TarInfo(name=f"sketch/{sketch_name}_ino.cpp")
            ti.size = len(gen_cpp)
            tf.addfile(ti, io.BytesIO(gen_cpp))

        for sf in (*cpp_files, *hdr_files):
            tf.add(sf, arcname=f"sketch/{sf.name}")

        if (sketch_dir / "smallfs").is_dir():
            for sfs_file in (sketch_dir / "smallfs").iterdir():
                if sfs_file.is_file():
                    tf.add(sfs_file, arcname=f"sketch/smallfs/{sfs_file.name}")

    build_out = ROOT / ".build" / sketch_name
    build_out.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="modal_papilio_") as td:
        payload_path = Path(td) / "payload.tar.gz"
        out_json_path = Path(td) / "result.json"
        payload_path.write_bytes(buf.getvalue())

        cmd = [
            py_bin,
            "-W",
            "ignore",
            "-m",
            "modal",
            "run",
            str(MODAL_SCRIPT),
            "--payload",
            str(payload_path),
            "--sketch",
            sketch_name,
            "--out-json",
            str(out_json_path),
            "--zpu-tarball",
            str(zpu_tarball),
        ]
        if rebuild_core:
            cmd.append("--rebuild-core")

        t0 = time.monotonic()
        proc = subprocess.run(cmd, check=False)
        if proc.returncode != 0 or not out_json_path.is_file():
            raise RuntimeError(f"Modal build failed for '{sketch_name}' (exit {proc.returncode})")
        elapsed = time.monotonic() - t0

        res = json.loads(out_json_path.read_text(encoding="utf-8"))

    bin_path = build_out / f"{sketch_name}.bin"
    elf_path = build_out / f"{sketch_name}.elf"
    map_path = build_out / f"{sketch_name}.map"

    bin_path.write_bytes(base64.b64decode(res["bin_b64"]))
    elf_path.write_bytes(base64.b64decode(res["elf_b64"]))
    map_path.write_text(res["map_text"], encoding="utf-8")

    if res.get("sfs_b64"):
        (build_out / "smallfs.dat").write_bytes(base64.b64decode(res["sfs_b64"]))

    ok(f"Modal build -> {bin_path} ({res['bin_size']} bytes in {elapsed:.1f}s)")
    for line in res.get("size_output", "").splitlines():
        print(f"       {line}")
    return bin_path


def cmd_status(args: argparse.Namespace) -> int:
    info("Papilio Pro LX9 + Akai MPK mini + Modal Toolchain Status (Pi 4)")
    tty = Path(args.port)
    if tty.exists():
        real_tty = tty.resolve()
        lat_file = Path(f"/sys/bus/usb-serial/devices/{real_tty.name}/latency_timer")
        lat = lat_file.read_text().strip() if lat_file.is_file() else "?"
        ok(f"ZPUino Serial Port: {tty} -> {real_tty} (FTDI latency_timer={lat} ms)")
    else:
        warn(f"ZPUino Serial Port {tty} not found (check Mini-USB cable)")

    jtag = subprocess.run(["openFPGALoader", "-c", "ft2232", "--detect"], capture_output=True, text=True, check=False)
    if "xc6slx9" in (jtag.stdout + jtag.stderr).lower():
        ok("Spartan-6 JTAG (Channel A): XC6SLX9 detected (IDCODE 0x04001093)")
    else:
        warn(f"Spartan-6 JTAG detect issue:\n{jtag.stdout}\n{jtag.stderr}")

    alsa = subprocess.run(["aconnect", "-l"], capture_output=True, text=True, check=False)
    mpk_lines = [ln.strip() for ln in alsa.stdout.splitlines() if "mpk" in ln.lower()]
    if mpk_lines:
        ok(f"ALSA USB-MIDI Controller: {mpk_lines[0]}")
    else:
        warn("Akai MPK mini not currently listed in `aconnect -l`")

    zpu_prog = resolve_zpuinoprogrammer()
    ok(f"Native ARM64 SDRAM Uploader: {zpu_prog}")

    py_bin = resolve_modal_python()
    authed, detail = check_modal_auth(py_bin)
    if authed:
        first_line = detail.splitlines()[0] if detail else "authenticated"
        ok(f"Modal Remote Builder ({py_bin}): READY ({first_line})")
    else:
        warn("Modal Remote Builder: NOT AUTHENTICATED YET -> run `modal token set --token-id <ak-...> --token-secret <as-...>`")
    return 0


def cmd_flash_circuit(args: argparse.Namespace) -> int:
    bit_map = {
        "retrocade": ROOT / "bitstreams" / "zpuino2_retrocade_lx9.bit",
        "retrocade-1.3": DESIGNLAB_DIR / "DesignLab_Examples" / "Audio_RetroCade_Synth" / "circuit" / "RetroCade-1.3-zpuino-2.0-PapilioPro-S6LX9-RetroCade-1.3.bit",
    }
    bit_path = bit_map.get(args.circuit.lower(), Path(args.circuit))
    if not bit_path.is_file():
        raise RuntimeError(f"Bitstream not found: {bit_path}")

    with UploadLock():
        if args.sram:
            info(f"Loading FPGA bitstream into Spartan-6 SRAM (<1.5s, non-persistent): {bit_path}")
            subprocess.run(["openFPGALoader", "-c", "ft2232", str(bit_path)], check=True)
            ok("Bitstream live in Spartan-6 SRAM!")
        else:
            info(f"Flashing FPGA bitstream permanently to Macronix 64Mbit SPI Flash: {bit_path}")
            subprocess.run(
                [
                    "openFPGALoader",
                    "-c",
                    "ft2232",
                    "--fpga-part",
                    "xc6slx9tqg144",
                    "--unprotect-flash",
                    "-f",
                    str(bit_path),
                ],
                check=True,
            )
            subprocess.run(["openFPGALoader", "-c", "ft2232", "-r"], check=True)
            ok("Bitstream permanently flashed to SPI Flash and booted!")
    return 0


def cmd_build(args: argparse.Namespace) -> int:
    build_sketch_via_modal(args.sketch, rebuild_core=args.rebuild_core)
    return 0


def cmd_upload(args: argparse.Namespace) -> int:
    args.sketch = clean_cli_path(args.sketch)
    target = Path(args.sketch).resolve()
    sketch_dir = target.parent if target.is_file() else target
    sketch_name = sketch_dir.name
    bin_path = ROOT / ".build" / sketch_name / f"{sketch_name}.bin"

    if not args.skip_build or not bin_path.is_file():
        bin_path = build_sketch_via_modal(args.sketch, rebuild_core=args.rebuild_core)

    zpu_prog = resolve_zpuinoprogrammer()
    cmd = [zpu_prog, "-s", "1000000", "-R"]
    if not args.to_flash:
        cmd.append("-U")
    cmd += ["-d", args.port, "-b", str(bin_path)]

    sfs_path = bin_path.parent / "smallfs.dat"
    if args.to_flash and sfs_path.is_file():
        cmd += ["-e", str(sfs_path)]

    dest_label = "SPI Flash (persistent)" if args.to_flash else "8 MB SDRAM (<1s fast loop)"
    info(f"Uploading '{sketch_name}' ({bin_path.stat().st_size} bytes) -> {dest_label} over {args.port} @ 1,000,000 baud...")
    with UploadLock():
        t0 = time.monotonic()
        proc = subprocess.run(cmd, check=False)
        if proc.returncode != 0:
            warn("Bootloader reset via DTR missed; reloading FPGA from SPI Flash via JTAG and retrying...")
            subprocess.run(["openFPGALoader", "-c", "ft2232", "-r"], check=False)
            time.sleep(0.5)
            subprocess.run(cmd, check=True)
        elapsed = time.monotonic() - t0
    ok(f"Sketch '{sketch_name}' live on Papilio Pro ({elapsed:.2f}s upload)!")
    return 0


def cmd_monitor(args: argparse.Namespace) -> int:
    import serial

    info(f"Opening Serial Monitor on {args.port} @ {args.baud} baud (Ctrl+C to exit; MIDI bridge paused while open)")
    with UploadLock():
        with serial.Serial(args.port, args.baud, timeout=0.1) as ser:
            try:
                while True:
                    chunk = ser.read(256)
                    if chunk:
                        sys.stdout.write(chunk.decode("utf-8", errors="replace"))
                        sys.stdout.flush()
            except KeyboardInterrupt:
                print("\n==> Closed serial monitor.")
    return 0


def cmd_sim_rtl(args: argparse.Namespace) -> int:
    rtl_dir = ROOT / "rtl"
    v_files = sorted(rtl_dir.glob("*.v"))
    if not v_files:
        raise RuntimeError(f"No Verilog files found in {rtl_dir}")

    py_bin = resolve_modal_python()
    synth_sources = {
        vf.name: vf.read_text(encoding="utf-8") + "\n"
        for vf in v_files
        if not vf.name.startswith("tb_")
    }
    all_sources = {vf.name: vf.read_text(encoding="utf-8") + "\n" for vf in v_files}
    info(f"Running Verilator lint + Icarus Verilog testbench on Modal CPU ({', '.join(all_sources.keys())})...")

    with tempfile.TemporaryDirectory(prefix="modal_rtl_") as td:
        lint_src_json = Path(td) / "lint_sources.json"
        sim_src_json = Path(td) / "sim_sources.json"
        lint_out = Path(td) / "lint.json"
        sim_out = Path(td) / "sim.json"
        lint_src_json.write_text(json.dumps(synth_sources), encoding="utf-8")
        sim_src_json.write_text(json.dumps(all_sources), encoding="utf-8")

        subprocess.run(
            [
                py_bin, "-W", "ignore", "-m", "modal", "run", str(MODAL_SCRIPT),
                "--rtl-json", str(lint_src_json),
                "--top-module", "papedal_pcm_stream_top",
                "--out-json", str(lint_out),
            ],
            check=True,
        )
        lint_res = json.loads(lint_out.read_text(encoding="utf-8"))
        if lint_res.get("lint_output"):
            print(lint_res["lint_output"])
        if not lint_res.get("lint_ok"):
            raise RuntimeError("Verilator -Wall lint failed")

        subprocess.run(
            [
                py_bin, "-W", "ignore", "-m", "modal", "run", str(MODAL_SCRIPT),
                "--rtl-json", str(sim_src_json),
                "--top-module", "tb_papedal_pcm_stream",
                "--run-tb",
                "--out-json", str(sim_out),
            ],
            check=True,
        )
        sim_res = json.loads(sim_out.read_text(encoding="utf-8"))
        sim_stdout = sim_res.get("sim_output", "")
        print(sim_stdout)
        if not sim_res.get("sim_ok") or "PASS:" not in sim_stdout:
            raise RuntimeError("RTL testbench failed")
    ok("Spartan-6 Digital PCM Streamer RTL lint + testbench PASSED!")
    return 0


def main() -> int:
    p = argparse.ArgumentParser(description="Papilio Pro + RetroCade Pi 4 CLI (Modal x86_64 remote compiler)")
    p.add_argument(
        "action",
        nargs="?",
        default="status",
        choices=["status", "flash-circuit", "build", "upload", "monitor", "sim-rtl"],
    )
    p.add_argument("sketch", nargs="?", default=str(ROOT / "sketches" / "papedal_fpga_pcm"))
    p.add_argument("--port", default=DEFAULT_TTY, help="Papilio Channel B serial port (default: /dev/papilio-tty)")
    p.add_argument("--baud", type=int, default=1000000, help="Serial monitor baud rate (default: 1000000 for FPGA PCM)")
    p.add_argument("--circuit", default="retrocade", help="Bitstream alias or .bit path for flash-circuit")
    p.add_argument("--sram", action="store_true", help="Load bitstream to volatile FPGA SRAM (<1.5s) instead of SPI Flash")
    p.add_argument("--to-flash", action="store_true", help="Write sketch permanently to SPI Flash instead of 8MB SDRAM")
    p.add_argument("--skip-build", action="store_true", help="Upload existing .build/<sketch>/<sketch>.bin without Modal build")
    p.add_argument("--rebuild-core", action="store_true", help="Force recompile of cached ZPUino 2.0 core.a on Modal")
    args = p.parse_args()

    dispatch = {
        "status": cmd_status,
        "flash-circuit": cmd_flash_circuit,
        "build": cmd_build,
        "upload": cmd_upload,
        "monitor": cmd_monitor,
        "sim-rtl": cmd_sim_rtl,
    }
    return dispatch[args.action](args)


if __name__ == "__main__":
    raise SystemExit(main())