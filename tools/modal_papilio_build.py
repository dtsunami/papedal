#!/usr/bin/env python3
"""Ephemeral Modal x86_64 Builder for Papilio Pro ZPUino 2.0 & Spartan-6 RTL (`tools/modal_papilio_build.py`).

Farms out x86_64 ZPUino C/C++ cross-compilation (`zpu-elf-gcc` / `zpu-elf-g++`) and Verilator/Icarus
RTL verification from the Raspberry Pi 4 to an ephemeral Modal CPU container:
  - Zero standing deployment (`modal run`, NEVER `modal deploy`; `baffle-` prefix for reaper safety).
  - $0 GPU cost (runs on fast 4-vCPU x86_64 container).
  - Caches `zpu_tools_linux64` and compiled `core_papilio_pro.a` inside Modal Volume `papedal-build-cache`
    so repeat sketch compiles transfer <50 KB and finish in ~1-2 seconds.
"""

from __future__ import annotations

import base64
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path
from typing import Any

import modal

APP_NAME = "baffle-papedal-build"
CACHE_VOL_NAME = "papedal-build-cache"

app = modal.App(APP_NAME)
cache_vol = modal.Volume.from_name(CACHE_VOL_NAME, create_if_missing=True)

builder_image = (
    modal.Image.debian_slim(python_version="3.11")
    .apt_install("bzip2", "make", "iverilog", "verilator")
)

BOARD_FLAGS = [
    "-D__ZPUINO_PAPILIO_PRO__",
    "-DBOARD_ID=0xB4041700",
    "-DBOARD_MEMORYSIZE=0x800000",
    "-DF_CPU=96000000L",
    "-DARDUINO=158",
]

BASE_FLAGS = [
    "-c",
    "-DZPU",
    "-DZPUINO_ACCEL",
    "-Wall",
    "-O2",
    "-fno-reorder-blocks",
    "-fno-reorder-blocks-and-partition",
    "-fno-prefetch-loop-arrays",
    "-fno-gcse",
    "-ffunction-sections",
    "-fdata-sections",
    "-nostartfiles",
    "-mmult",
    "-mdiv",
    "-mno-callpcrel",
    "-mno-pushspadd",
    "-mno-poppcrel",
    *BOARD_FLAGS,
]


def _run_checked(cmd: list[str], cwd: str | None = None) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        msg = (
            f"Command failed (exit {proc.returncode}): {' '.join(cmd)}\n"
            f"--- stdout ---\n{proc.stdout}\n"
            f"--- stderr ---\n{proc.stderr}"
        )
        raise RuntimeError(msg)
    return proc


@app.function(
    image=builder_image,
    volumes={"/cache": cache_vol},
    cpu=4.0,
    memory=4096,
    timeout=300,
)
def check_toolchain_cached() -> dict[str, bool]:
    cache_vol.reload()
    zpu_gcc = Path("/cache/toolchain/tools/zpu/bin/zpu-elf-g++")
    core_a = Path("/cache/core_papilio_pro_v2/core.a")
    return {
        "has_toolchain": zpu_gcc.is_file(),
        "has_core": core_a.is_file(),
    }


@app.function(
    image=builder_image,
    volumes={"/cache": cache_vol},
    cpu=4.0,
    memory=4096,
    timeout=600,
)
def seed_toolchain_tarball(tar_bz2_bytes: bytes) -> str:
    """Unpack `zpu_tools_linux64.tar.bz2` once into the persistent Modal Volume."""
    cache_vol.reload()
    dest = Path("/cache/toolchain")
    zpu_gcc = dest / "tools" / "zpu" / "bin" / "zpu-elf-g++"
    if not zpu_gcc.is_file():
        if dest.exists():
            shutil.rmtree(dest)
        dest.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(suffix=".tar.bz2", delete=False) as tf:
            tf.write(tar_bz2_bytes)
            tmp_tar = tf.name
        try:
            _run_checked(["tar", "-xjf", tmp_tar, "-C", str(dest)])
        finally:
            os.unlink(tmp_tar)
        cache_vol.commit()
    ver = _run_checked([str(zpu_gcc), "--version"]).stdout.splitlines()[0]
    return ver


@app.function(
    image=builder_image,
    volumes={"/cache": cache_vol},
    cpu=4.0,
    memory=4096,
    timeout=600,
)
def compile_zpuino_sketch(
    payload_tar_gz: bytes,
    sketch_name: str,
    rebuild_core: bool = False,
) -> dict[str, Any]:
    """Compile ZPUino 2.0 core (cached), libraries, and sketch on x86_64 Modal CPU."""
    cache_vol.reload()
    zpu_bin = Path("/cache/toolchain/tools/zpu/bin")
    gcc = str(zpu_bin / "zpu-elf-gcc")
    gpp = str(zpu_bin / "zpu-elf-g++")
    ar = str(zpu_bin / "zpu-elf-ar")
    objcopy = str(zpu_bin / "zpu-elf-objcopy")
    size_exe = str(zpu_bin / "zpu-elf-size")
    mksfs = str(zpu_bin / "mksmallfs")

    if not Path(gpp).is_file():
        raise RuntimeError("ZPU toolchain missing in /cache/toolchain — run seed_toolchain_tarball first.")

    work = Path(tempfile.mkdtemp(prefix="papedal_build_"))
    try:
        with tarfile.open(fileobj=io.BytesIO(payload_tar_gz), mode="r:gz") as tf:
            tf.extractall(work)

        core_dir = work / "core"
        libs_dir = work / "libs"
        sketch_dir = work / "sketch"
        out_dir = work / "out"
        out_dir.mkdir(parents=True, exist_ok=True)

        # 1. Build or reuse cached ZPUino 2.0 Papilio Pro core.a
        core_cache_dir = Path("/cache/core_papilio_pro_v2")
        core_archive = core_cache_dir / "core.a"
        if rebuild_core or not core_archive.is_file():
            if core_cache_dir.exists():
                shutil.rmtree(core_cache_dir)
            core_cache_dir.mkdir(parents=True, exist_ok=True)
            core_sources = sorted(
                p for p in core_dir.iterdir()
                if p.is_file() and p.suffix in (".S", ".s", ".c", ".cpp")
            )
            for cf in core_sources:
                obj = core_cache_dir / (cf.name + ".o")
                if cf.suffix == ".cpp":
                    cmd = [gpp, *BASE_FLAGS, "-fno-exceptions", "-fno-rtti", f"-I{core_dir}", str(cf), "-o", str(obj)]
                elif cf.suffix in (".S", ".s"):
                    cmd = [gcc, "-DASSEMBLY", *BASE_FLAGS, f"-I{core_dir}", str(cf), "-o", str(obj)]
                else:
                    cmd = [gcc, *BASE_FLAGS, f"-I{core_dir}", str(cf), "-o", str(obj)]
                _run_checked(cmd)
                _run_checked([ar, "rcs", str(core_archive), str(obj)])
            cache_vol.commit()

        # 2. Collect include directories
        inc_flags = [f"-I{core_dir}", f"-I{sketch_dir}"]
        lib_folders: list[Path] = []
        if libs_dir.is_dir():
            for ld in sorted(p for p in libs_dir.iterdir() if p.is_dir()):
                lib_folders.append(ld)
                inc_flags.append(f"-I{ld}")
                if (ld / "utility").is_dir():
                    inc_flags.append(f"-I{ld / 'utility'}")

        # 3. Compile libraries
        all_objects: list[str] = []
        for ld in lib_folders:
            lib_out = out_dir / f"lib_{ld.name}"
            lib_out.mkdir(parents=True, exist_ok=True)
            lib_srcs = sorted(
                p for p in ld.iterdir()
                if p.is_file() and p.suffix in (".c", ".cpp", ".S", ".s")
            )
            if (ld / "utility").is_dir():
                lib_srcs += sorted(
                    p for p in (ld / "utility").iterdir()
                    if p.is_file() and p.suffix in (".c", ".cpp", ".S", ".s")
                )
            for ls in lib_srcs:
                obj = lib_out / (ls.name + ".o")
                if ls.suffix == ".cpp":
                    cmd = [gpp, *BASE_FLAGS, "-fno-exceptions", "-fno-rtti", *inc_flags, str(ls), "-o", str(obj)]
                elif ls.suffix in (".S", ".s"):
                    cmd = [gcc, "-DASSEMBLY", *BASE_FLAGS, *inc_flags, str(ls), "-o", str(obj)]
                else:
                    cmd = [gcc, *BASE_FLAGS, *inc_flags, str(ls), "-o", str(obj)]
                _run_checked(cmd)
                all_objects.append(str(obj))

        # 4. Compile sketch sources
        sketch_srcs = sorted(
            p for p in sketch_dir.iterdir()
            if p.is_file() and p.suffix in (".c", ".cpp", ".S", ".s")
        )
        if not sketch_srcs:
            raise RuntimeError(f"No .c/.cpp sources found in sketch payload for {sketch_name}")

        for sf in sketch_srcs:
            obj = out_dir / (sf.name + ".o")
            if sf.suffix == ".c":
                cmd = [gcc, *BASE_FLAGS, *inc_flags, str(sf), "-o", str(obj)]
            elif sf.suffix in (".S", ".s"):
                cmd = [gcc, "-DASSEMBLY", *BASE_FLAGS, *inc_flags, str(sf), "-o", str(obj)]
            else:
                cmd = [gpp, *BASE_FLAGS, "-fno-exceptions", "-fno-rtti", *inc_flags, str(sf), "-o", str(obj)]
            _run_checked(cmd)
            all_objects.append(str(obj))

        # 5. Link ELF & extract raw binary
        elf_path = out_dir / f"{sketch_name}.elf"
        bin_path = out_dir / f"{sketch_name}.bin"
        map_path = out_dir / f"{sketch_name}.map"

        link_cmd = [
            gpp,
            "-O2",
            "-nostartfiles",
            "-Wl,-T",
            f"-Wl,{core_dir / 'zpuino.lds'}",
            "-Wl,--relax",
            "-Wl,--gc-sections",
            f"-Wl,-Map,{map_path}",
            "--cref",
            "-o",
            str(elf_path),
            f"-L{out_dir}",
            "-lm",
            "-Wl,--warn-common",
            "-Wl,--warn-section-align",
            *all_objects,
            "-Wl,--start-group",
            str(core_archive),
            "-lm",
            "-Wl,--end-group",
        ]
        _run_checked(link_cmd)
        _run_checked([objcopy, "-O", "binary", str(elf_path), str(bin_path)])
        size_res = _run_checked([size_exe, str(elf_path)])

        sfs_bytes = None
        if (sketch_dir / "smallfs").is_dir() and Path(mksfs).is_file():
            sfs_path = out_dir / "smallfs.dat"
            _run_checked([mksfs, str(sfs_path), str(sketch_dir / "smallfs")])
            if sfs_path.is_file():
                sfs_bytes = sfs_path.read_bytes()

        bin_bytes = bin_path.read_bytes()
        return {
            "sketch": sketch_name,
            "bin_b64": base64.b64encode(bin_bytes).decode("ascii"),
            "bin_size": len(bin_bytes),
            "bin_sha256": hashlib.sha256(bin_bytes).hexdigest(),
            "elf_b64": base64.b64encode(elf_path.read_bytes()).decode("ascii"),
            "map_text": map_path.read_text(encoding="utf-8", errors="replace"),
            "sfs_b64": base64.b64encode(sfs_bytes).decode("ascii") if sfs_bytes else None,
            "size_output": size_res.stdout.strip(),
        }
    finally:
        shutil.rmtree(work, ignore_errors=True)


@app.function(
    image=builder_image,
    cpu=4.0,
    memory=4096,
    timeout=300,
)
def lint_and_sim_verilog(sources: dict[str, str], top_module: str, run_tb: bool = False) -> dict[str, Any]:
    """Farm out Verilator lint + Icarus Verilog testbench runs to Modal CPU."""
    work = Path(tempfile.mkdtemp(prefix="papedal_rtl_"))
    try:
        v_files: list[str] = []
        for rel_name, content in sources.items():
            dst = work / rel_name
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(content, encoding="utf-8")
            if dst.suffix in (".v", ".sv"):
                v_files.append(str(dst))

        lint = subprocess.run(
            ["verilator", "--lint-only", "-Wall", "--top-module", top_module, *v_files],
            cwd=str(work),
            capture_output=True,
            text=True,
            check=False,
        )
        sim_out = ""
        sim_rc = 0
        if run_tb:
            vvp_out = work / "sim.vvp"
            comp = _run_checked(["iverilog", "-g2012", "-s", top_module, "-o", str(vvp_out), *v_files], cwd=str(work))
            sim = subprocess.run(["vvp", str(vvp_out)], cwd=str(work), capture_output=True, text=True, check=False)
            sim_rc = sim.returncode
            sim_out = (comp.stdout + "\n" + sim.stdout + "\n" + sim.stderr).strip()

        return {
            "lint_ok": lint.returncode == 0,
            "lint_output": (lint.stdout + "\n" + lint.stderr).strip(),
            "sim_ok": sim_rc == 0,
            "sim_output": sim_out,
        }
    finally:
        shutil.rmtree(work, ignore_errors=True)


@app.local_entrypoint()
def main(
    payload: str = "",
    sketch: str = "",
    out_json: str = "",
    zpu_tarball: str = "",
    rebuild_core: bool = False,
    rtl_json: str = "",
    top_module: str = "",
    run_tb: bool = False,
) -> None:
    if rtl_json and top_module and out_json:
        sources = json.loads(Path(rtl_json).read_text(encoding="utf-8"))
        print(f"[modal-papilio] Running Verilator/Icarus RTL check for '{top_module}' on Modal CPU...")
        res = lint_and_sim_verilog.remote(sources, top_module, run_tb=run_tb)
        Path(out_json).write_text(json.dumps(res), encoding="utf-8")
        print(f"[modal-papilio] RTL lint_ok={res['lint_ok']} sim_ok={res['sim_ok']}")
        return

    if not payload or not sketch or not out_json:
        raise SystemExit("Usage: modal run tools/modal_papilio_build.py --payload <tar.gz> --sketch <name> --out-json <json>")

    status = check_toolchain_cached.remote()
    if not status.get("has_toolchain"):
        if not zpu_tarball or not Path(zpu_tarball).is_file():
            raise SystemExit(f"Modal cache needs initial ZPU toolchain tarball, not found at: {zpu_tarball}")
        print(f"[modal-papilio] Seeding ZPUino x86_64 toolchain into Modal Volume '{CACHE_VOL_NAME}' (one-time)...")
        ver = seed_toolchain_tarball.remote(Path(zpu_tarball).read_bytes())
        print(f"[modal-papilio] Cached remote compiler: {ver}")

    print(f"[modal-papilio] Compiling sketch '{sketch}' on Modal x86_64 CPU...")
    res = compile_zpuino_sketch.remote(
        Path(payload).read_bytes(),
        sketch,
        rebuild_core=rebuild_core,
    )
    Path(out_json).write_text(json.dumps(res), encoding="utf-8")
    print(f"[modal-papilio] Build complete: {res['bin_size']} bytes (sha256={res['bin_sha256'][:12]}...)")