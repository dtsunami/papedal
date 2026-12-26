# `papedal` — Pure Digital Spartan-6 FPGA Synth, Distortion Rig & Pi 4 Web DAW

Turns a **Papilio Pro LX9 (`XC6SLX9` Spartan-6 + 8 MB SDRAM)** + **RetroCade MegaWing**, an **Akai MPK mini 3**, and a **Raspberry Pi 4 (2 GB)** into a cable-free digital FPGA synthesizer, 5-circuit hardware/WebAudio distortion stompbox, and LAN browser DAW.

---

## Current System Status (Verified Hardware-in-the-Loop)

| Subsystem | Status | Notes |
| :--- | :---: | :--- |
| **Option 3 Pure Digital FPGA PCM Stream** | **WORKING** | Streams lossless 16-bit signed PCM (`20,000 Hz` crystal-locked on ZPUino 2.0 @ 96 MHz, `312.5` packets/sec, `0` seq drops, `0` checksum errors) over Mini-USB FT2232D Channel B (`/dev/papilio-tty` @ `1,000,000` baud) with **zero analog audio cables**. |
| **Bare-Metal 32 kHz Spartan-6 Verilog Core** | **VERIFIED** | `rtl/papedal_pcm_stream_top.v` + `tb_papedal_pcm_stream.v` (`Verilator -Wall` 0-warning clean & self-checking 1M-baud UART PCM Icarus testbench via `python3 papilio.py sim-rtl`). |
| **Akai MPK mini 3 Full-Duplex MIDI** | **WORKING** | Sub-millisecond ALSA USB-MIDI polling on Pi 4 (`MPK mini 3 MIDI 1`) forwarding notes, pitch bend, pads, and `CC 70..85` over the same `1,000,000`-baud UART while receiving PCM audio. |
| **FastAPI Dual HTTP + HTTPS Web DAW** | **WORKING** | `web/server.py` (`~54 MB` RSS on 2 GB Pi 4) serves HTTP (`:8090`) and SAN-TLS HTTPS (`:8443`), custom SVG favicon, `AudioWorklet` fractional resampler (`20k/32k -> 48 kHz`), 4-track looper, `.WAV` recorder, and **Pedalboard Split Mode** (`Pad 8` / `Tab`). |
| **External Guitar / Focusrite Saffire 6 Line-In** | **WORKING (HTTPS)** | Opening `https://<pi-ip>:8443` unlocks browser `navigator.mediaDevices.getUserMedia` Secure Context + input device selector dropdown to route live guitar/line-in into **PAPEDAL DRIVE** + 4×12 Cab Sim. |
| **Modal Remote x86_64 Build Pipeline** | **WORKING** | `python3 papilio.py upload sketches/papedal_fpga_pcm` compiles on ephemeral 4-vCPU Modal containers in ~10s (keeping Pi 4 RAM free) and flashes SDRAM in `0.24s` or SPI Flash (`--to-flash`) in `0.77s`. |
| **RetroCade MegaWing 16×2 Character LCD** | **HARDWARE ISSUE / INVESTIGATING** | Shows **solid blocks on Row 1 and blank on Row 2** when `WING_C_14 = LOW (GND)`, and blanks completely when `WING_C_14 = Hi-Z (INPUT)`. Proves LCD power + `WC14` contrast control work, while HD44780 4-bit init nibbles on **Wing B (`WB4..WB10`)** are not being latched by the glass (likely 3.3V FPGA `V_OH` vs 5.15V Pi VBUS `0.7×VDD = 3.6V` `V_IH` threshold on ST7066 clone, or a physical open pin/solder joint on `WB4..WB10`). |

---

## Quick Start (Raspberry Pi 4)

```bash
cd ~/papedal

# 1. Start (or verify) the persistent HTTP (:8090) + HTTPS (:8443) Web DAW & FPGA PCM server
~/papedal/.venv/bin/python tools/verify_fpga_pcm_stream.py --keep-server

# 2. Open in your PC browser:
#    - FPGA PCM + Synth DAW (HTTP):        http://papedal.local:8090
#    - Guitar / Saffire 6 Line-In (HTTPS): https://papedal.local:8443

# 3. Check hardware, JTAG, ALSA MIDI, and Modal compiler status
python3 papilio.py status

# 4. Compile on Modal & upload FPGA PCM firmware (add --to-flash to persist across power cycles)
python3 papilio.py upload sketches/papedal_fpga_pcm --to-flash

# 5. Lint & simulate bare-metal Spartan-6 Verilog PCM core
python3 papilio.py sim-rtl
```

## Key Files

* `sketches/papedal_fpga_pcm/papedal_fpga_pcm.cpp` — ZPUino 2.0 4-voice polyphonic synth, Chamberlin resonant SVF, 5-mode FPGA distortion, SDRAM chorus/echo, 16×2 LCD HUD, and `1,000,000`-baud 16-bit PCM packet streamer.
* `sketches/papedal_synth/papedal_synth.cpp` — Classic `115,200`-baud dual-MIDI sketch driving the virtual MOS 6581 SID (Slot 14) + Yamaha YM2149 (Slot 13) out of RetroCade Audio Jack 1.
* `rtl/papedal_pcm_stream_top.v` & `rtl/papedal_pcm_stream.ucf` — Pure bare-metal Spartan-6 Verilog `32 kHz` digital PCM synth + hardware distortion core.
* `web/server.py` & `web/static/` — Dual HTTP/HTTPS FastAPI WebSocket binary PCM router & 48 kHz WebAudio DAW / Distortion Pedal UI.
* `papilio.py` & `tools/modal_papilio_build.py` — ARM64 Pi 4 CLI + ephemeral Modal `x86_64` ZPUino compiler & Verilator/Icarus runner.
* `RUNBOOK_PAPEDAL_PI4_BAFFLE.md` — Full hardware architecture, pinout tables, bring-up steps, and troubleshooting guide.