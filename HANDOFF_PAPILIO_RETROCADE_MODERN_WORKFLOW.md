# Papilio Pro LX9 + RetroCade MegaWing: Session Handoff, Windows 11 Debug Learnings & Future Roadmap

**Date:** 2026-12-24  
**Workspace:** `G:\dfstar\papillo\`  
**Toolchain Root:** `C:\DesignLab\` (used strictly for headless CLI compilers, bitstreams, and libraries — **no Java IDE required**)  
**Hardware Verified:** Papilio Pro v1.3 (`XC6SLX9` Spartan-6 FPGA, 8 MB SDRAM, 64 Mbit Macronix SPI Flash) + RetroCade MegaWing + Focusrite Saffire 6 USB

---

## 0. Raspberry Pi 4 + Option 3 Pure Digital FPGA PCM Status (2026-12-25 Update)

* **Option 3 Pure Digital FPGA PCM Stream (`sketches/papedal_fpga_pcm` + `rtl/papedal_pcm_stream_top.v`):** **LIVE & PERSISTED IN SPI FLASH.** Streams lossless 16-bit signed PCM (`20,000 Hz` crystal-locked on ZPUino 2.0 @ 96 MHz, `312.5` packets/sec, `0` drops, `0` CRC errors) over Mini-USB FT2232D Channel B (`/dev/papilio-tty` @ `1,000,000` baud) with **zero analog audio cables**, while receiving full-duplex MIDI from the **Akai MPK mini 3** and Web DAW.
* **Dual HTTP (`:8090`) + HTTPS (`:8443`) Web DAW (`web/server.py`, `~54 MB` RSS on 2 GB Pi 4):** Serves the 48 kHz `AudioWorklet` resampler, 5-mode FPGA/WebAudio Distortion Stompbox, 4×12 Cab Sim, custom SVG favicon, and HTTPS Secure-Context `getUserMedia` input picker for routing external Guitar / Focusrite Saffire 6 Line-In.
* **RetroCade MegaWing 16×2 LCD Status:** Currently showing **solid blocks on Row 1 and blank on Row 2** with `WING_C_14 = LOW (GND)`, and turning off completely when `WING_C_14 = Hi-Z (INPUT)`. That signature confirms **5V LCD power and `WC14` contrast control are intact**, while the HD44780/ST7066 controller is remaining in its power-on 1-line (`N=0`) default because 4-bit nibbles on **Wing B (`WB4..WB10`)** are not latching (either Pi 4 `5.15V` VBUS pushing ST7066 `0.7×VDD = 3.60V` `V_IH` above Spartan-6 `3.3V` logic levels, or an unseated/open pin on `WB4..WB10` — see `RUNBOOK_PAPEDAL_PI4_BAFFLE.md` Section 9).

---

## 1. Windows 11 Workstation Bring-Up State (Verified End-to-End)

The legacy 2013–2017 DesignLab Java GUI has been **completely replaced** by a fast, zero-Java **PowerShell CLI + VS Code** workflow:

* **USB & JTAG (`VID_0403&PID_6010`):** Running official Microsoft WHQL-signed FTDI drivers (`FTDIBUS` + `FTSER2K`).
  * **Channel A (`Dual RS232 A`):** Dedicated to JTAG (`Load VCP` unchecked in Device Manager so no rogue COM port locks JTAG). Detects `XC6SLX9` (`IDCODE = 0x24001093`) reliably.
  * **Channel B (`Dual RS232 B` → `COM5`):** Dedicated to ZPUino high-speed serial (`1,000,000` baud sketch upload + `115200` baud Serial Monitor / USB-MIDI).
* **SPI Flash Circuit Loaded:** Flashed with the **340 KB ZPUino 2.0 RetroCade FPGA bitstream** (`C:\DesignLab\examples\Audio_RetroCade_Synth\circuit\LX9\papilio_pro.bit`, Board ID `0xB4041700`). Because it is stored in SPI Flash, **it persists across power cycles** — you do not need to re-flash the `.bit` file unless changing FPGA hardware circuits.
* **Sketch Build & Upload Pipeline (`papilio.ps1`):** Compiles C++ / `.ino` sketches in ~1 second and uploads straight to the Papilio Pro's 8 MB SDRAM (`-U`) over `COM5` in < 1 second, verified with live audio output from both the **Yamaha YM2149** and **Commodore 64 MOS 6581 SID** virtual chips + 16×2 LCD + 5-way joystick (`sketches\hello_retrocade\hello_retrocade.cpp`).

---

## 2. Workspace Files & Quick-Reference Commands

| Path | Purpose |
| :--- | :--- |
| `G:\dfstar\papillo\papilio.ps1` | **Primary CLI build/flash/upload/monitor tool** (`status`, `unlock`, `flash-circuit`, `build`, `upload`, `monitor`). |
| `G:\dfstar\papillo\.vscode\tasks.json` | VS Code build tasks (`Ctrl+Shift+B` builds & uploads the active sketch to SDRAM). |
| `G:\dfstar\papillo\.vscode\c_cpp_properties.json` | VS Code C/C++ IntelliSense config pointing at ZPUino 2.0 core & RetroCade libraries. |
| `G:\dfstar\papillo\sketches\hello_retrocade\hello_retrocade.cpp` | Verified ZPUino 2.0 starter sketch (YM2149 + C64 SID joystick synth + 16×2 LCD uptime counter). |
| `G:\dfstar\papillo\test_papilio_jtag.ps1` | Low-level `ftd2xx.dll` MPSSE loopback (`0xAA` → `FA AA`), pin-level, and JTAG `IDCODE` diagnostic. |
| `G:\dfstar\papillo\build_designlab_win10.ps1` | Headless assembler that unpacked and patched `C:\DesignLab` from the full `GadgetFactory/DesignLab` git clone. |
| `G:\dfstar\papillo\papilio_pro_retrocade_kid_playbook.md` | Kid-friendly starter curriculum & hardware teaching progression. |

### Everyday CLI Commands
```powershell
cd G:\dfstar\papillo

# Check USB, COM5, and Spartan-6 JTAG status
powershell -ExecutionPolicy Bypass -File .\papilio.ps1 status

# Free any hung USB/serial processes and reset FT2232D Channel A MPSSE
powershell -ExecutionPolicy Bypass -File .\papilio.ps1 unlock

# Compile & upload a sketch to 8 MB SDRAM (< 2 seconds total)
powershell -ExecutionPolicy Bypass -File .\papilio.ps1 upload .\sketches\hello_retrocade

# Upload a sketch permanently to SPI Flash (add -ToFlash)
powershell -ExecutionPolicy Bypass -File .\papilio.ps1 upload .\sketches\hello_retrocade -ToFlash

# Open interactive Serial Monitor on COM5 @ 115200 baud (press Q or Ctrl+C to exit)
powershell -ExecutionPolicy Bypass -File .\papilio.ps1 monitor -Baud 115200

# Flash an FPGA circuit to SPI Flash (-Circuit retrocade | retrocade-demo | vanilla | <path.bit>)
powershell -ExecutionPolicy Bypass -File .\papilio.ps1 flash-circuit -Circuit retrocade
```

---

## 3. Hard-Won Debug Learnings (Windows 11 + Legacy Papilio Stack)

If anything ever breaks on a new PC or after a Windows update, check this list first — every single item below bit us during bring-up and is now solved in `papilio.ps1`:

### A. Source Archive vs. Actual Precompiled Binaries
* **Symptom:** GitHub's `DesignLab_1.0.8` Release page only offers `Source code (zip)` — there is **no installer `.exe`** attached (GadgetFactory's old self-hosted download server is offline; see GitHub Issue #35). Extracting `Source code (zip)` leaves you without `papilio-prog.exe`, `zpu-elf-gcc.exe`, `zpuinoprogrammer.exe`, or `DesignLab_Examples`.
* **Fix:** A full `git clone --recursive https://github.com/GadgetFactory/DesignLab.git` contains all precompiled Windows tools inside `build\windows\zpu-tools32\`, `build\windows\zpu_tools.zip`, and `build\shared\tools\Papilio_Loader\programmer\win32\`, plus the `DesignLab_Examples` submodule.

### B. Windows 10/11 x64 Driver Signature Enforcement & Zadig Trap
* **Symptom:** DesignLab's bundled 2011–2015 `drivers\ftdibus.inf` / `dpinstx64.exe` are unsigned and blocked by Windows 11 Driver Signature Enforcement / HVCI.
* **Fix:** The Papilio Pro LX9 uses standard **FTDI FT2232D (`VID_0403&PID_6010`)** IDs. Use standard Microsoft WHQL-signed **FTDI CDM drivers** (via Windows Update or FTDI's website).
* **Do NOT use Zadig `WinUSB` if using `papilio-prog.exe`:** `papilio-prog.exe` links against FTDI's **`ftd2xx.dll`** (`FTDIBUS`), *not* `libusb`/`WinUSB`. (Only bind `WinUSB` to Interface 0 if switching exclusively to `openFPGALoader`, and never touch Interface 1 or `COM5` disappears.)

### C. FT2232D D2XX Index Reversal + Missing AN_135 Flow-Control Reset (`readusb: Timeout readusb`)
* **Symptom:** `papilio-prog.exe -j` fails with `readusb: Timeout readusb` and `terminate called after throwing an instance of 'io_exception'`.
* **Root Cause 1 (Index Reversal):** Windows 11 enumerated **`Dual RS232 B`** (UART) at **D2XX Index `0`** and **`Dual RS232 A`** (JTAG) at **D2XX Index `1`**. Without `-d "Dual RS232 A"`, `papilio-prog.exe` calls `FT_Open(0)`, opening Channel B (which has no MPSSE JTAG engine, so `FT_Read` returns 0 bytes forever).
* **Root Cause 2 (Stale Flow Control):** In `ioftdi.cpp`, `papilio-prog.exe` omits `FT_SetFlowControl(ftdi, FT_FLOW_NONE, 0, 0)` and `FT_SetBitMode(ftdi, 0, 0)`. If Windows' Serial Enumerator previously probed Channel A (`COM4`), hardware RTS/CTS flow control stalls the FT2232D MPSSE FIFO indefinitely.
* **Root Cause 3 (D2XX Handle Settle Delay):** On Windows 11, `FTDIBUS.SYS` needs ~150–250 ms after `FT_Close()` before a child `papilio-prog.exe` process can open the exclusive D2XX handle without `Could not access USB device 0403:6010`.
* **Fix:**
  1. Unchecked **`Load VCP`** on **`USB Serial Converter A`** in Device Manager → Properties → Advanced (eliminating `COM4` and dedicating Channel A to JTAG).
  2. `Invoke-FtdiChannelAPrep` in `papilio.ps1` opens Channel A via `ftd2xx.dll`, clears `FT_FLOW_NONE`, verifies MPSSE alive via `0xAA` → `0xFA 0xAA` sync, closes, waits 250 ms, and invokes `papilio-prog.exe -d "Dual RS232 A"`.

### D. Papilio Pro Power LED Is RED by Design
* On the Papilio Pro v1.3 PCB, the power indicator LED is **solid red** when 5V/3.3V/1.2V power is healthy. The green LED (`FPGA_LED_PIN = 49`) is a user FPGA GPIO LED and stays off unless driven HIGH by the loaded circuit/sketch.

### E. Windows 11 Smart App Control (SAC / WDAC) Selective Binary Blocks
* **Symptom:** `An Application Control policy has blocked this file` or `zpu-elf-g++.exe: cannot exec .../zpu-elf/bin/as.exe: Invalid argument`.
* **Root Cause:** Windows 11 Smart App Control blocked locally compiled unsigned C# `.exe` wrappers, `zpu-elf-objcopy.exe`, and the older duplicate binaries under `hardware\tools\zpu\zpu-elf\bin\as.exe`, **while allowing** `zpu-elf-gcc.exe`, `zpu-elf-g++.exe`, `zpu-elf-as.exe`, `zpu-elf-ar.exe`, `zpu-elf-ld.exe`, `zpuinoprogrammer.exe`, and `papilio-prog.exe` under `hardware\tools\zpu\bin\`.
* **Fix in `papilio.ps1`:**
  1. Automatically copies the SAC-allowed `zpu\bin\zpu-elf-*.exe` binaries over their blocked duplicates in `zpu\zpu-elf\bin\`.
  2. Implements an internal pure-.NET **ELF32 (`PT_LOAD` / `SHF_ALLOC`) to raw `.bin` extractor**, removing any dependency on the blocked `zpu-elf-objcopy.exe`.

### F. PowerShell `Push-Location` vs. Win32 Process CWD
* PowerShell's `Push-Location` updates `$PWD` inside PowerShell, **not** `[System.IO.Directory]::GetCurrentDirectory()`, which native Win32 `.exe` child processes inherit. Always set `[System.IO.Directory]::SetCurrentDirectory($progDir)` and pass full paths for `-b bscan_spi_lx9.bit`.

### G. ZPUino 1.0 (`0xA4041700`) vs. ZPUino 2.0 (`0xB4041700`) Bitfile Mismatch
* **Symptom:** `Board mismatch!!! Board is: 0xa4041700 ... Sketch is for: 0xb4041700 (ZPUino 2.0)`.
* **Root Cause:** `RetroCade-1.1-zpuino-1.0-PapilioPro-S6LX9-RetroCade-1.1.bit` (3 MB) is a legacy 2012 standalone demo image containing a ZPUino **1.0** soft-CPU. DesignLab 1.0.8's toolchain compiles for ZPUino **2.0** (`0xB4041700`).
* **Fix:** Use `examples\Audio_RetroCade_Synth\circuit\LX9\papilio_pro.bit` (**340 KB**, built Dec 2014), which contains `ZPUino_Papilio_Pro_V2` (`0xB4041700`) + `YM2149` + `SID 6581` + 4-channel audio splitter and flashes in ~25 seconds (`-Circuit retrocade` in `papilio.ps1`).

### H. ZPUino vs. Generic AVR Library Include Precedence
* `C:\DesignLab\libraries\LiquidCrystal` is the generic AVR version (pulls in `<stdio.h>`, conflicting with ZPUino's `zstdio.h` `typedef struct __zFILE FILE`). Always search `hardware\zpuino\zpu20\libraries` and `hardware\zpuino\libraries` **before** `libraries\`.

### I. Why We Retired the DesignLab Java GUI
* Even after patching out 32-bit JNA Registry handle truncation, batch `%~dp0` trailing-backslash quoting bugs, and `AStyleInterface.java`'s `System.exit(1)` on missing `astylej.dll`, the 2013 Java 8 Swing GUI lacks per-monitor High-DPI scaling (unreadable tiny text) and deadlocks inside `MessageSiphon` child-process pipes on Windows 11. VS Code + `papilio.ps1` eliminates every single GUI issue.

---

## 4. Hardware Architecture & Audio / Focusrite Saffire 6 Notes

### Active ZPUino 2.0 RetroCade FPGA Map (`circuit\LX9\papilio_pro.bit`)

| Wishbone Slot / Pin | Hardware Block | Notes / C++ API |
| :--- | :--- | :--- |
| **Slot 5** | `AUDIO_zpuino_wb_passthrough` | Raw 16-bit PCM DAC input into hardware mixer: `REGISTER(IO_SLOT(5), 1) = sample;` |
| **Slot 6** | `COMM_zpuino_wb_SPI` (`Analog 2`) | `ADC088S102` 8-ch, 8-bit, 1 MSPS SPI ADC (`CS = WING_C_5`). |
| **Slot 8** | `COMM_zpuino_wb_SPI` (`Analog 1`) | `ADC088S102` 8-ch, 8-bit, 1 MSPS SPI ADC (`CS = WING_C_9`). |
| **Slot 11** | `COMM_zpuino_wb_UART` (5-pin MIDI) | Opto-isolated 5-pin DIN `MIDI IN` (`WING_C_1`) & `MIDI OUT` (`WING_C_0`) @ `31250` baud. |
| **Slot 13** | `AUDIO_zpuino_wb_YM2149` | Virtual Yamaha YM2149 3-voice + noise arcade sound chip (`ym2149.setup(13)`). |
| **Slot 14** | `AUDIO_zpuino_wb_sid6581` | Virtual Commodore 64 MOS 6581 SID 3-voice + resonant LP/BP/HP filter (`sid.setup(14)`). |
| **`WING_BL0..BL3`** | `AUDIO_zpuino_sa_audiomixer` → `splitter4` | Hardware 18-bit Sigma-Delta DAC feeding **Audio Jack 1** (`BL1` Tip, `BL0` Ring) & **Audio Jack 2** (`BL3` Tip, `BL2` Ring). |
| **`WING_B_4..10` + `C_14`** | 16×2 Character LCD | `LiquidCrystal lcd(WING_B_10, WING_B_9, WING_B_8, WING_B_7, WING_B_6, WING_B_5, WING_B_4);` + `WING_C_14` LOW for contrast ref. |
| **`WING_B_11..15`** | 5-Way Mini-Joystick | Active-LOW (`LEFT=WB11/27`, `RIGHT=WB12/28`, `UP=WB13/29`, `DOWN=WB14/30`, `SELECT=WB15/31`). |
| **`WING_C_10..13`** | MicroSD Card Slot | `CS=WC13`, `MOSI=WC12`, `SCK=WC11`, `MISO=WC10`. |
| **`WING_A_0..15` (`WA0..15`)** | **16× Free 3.3V FPGA GPIOs** | Completely unused by RetroCade MegaWing — available for footswitches, Pi link, or I2S audio codecs! |

### Audio Outputs & Focusrite Saffire 6 USB Best Practices
1. **Unbalanced Stereo TRS (Not Balanced XLR):** Both 1/4" jacks on the MegaWing output identical in-phase mono-summed audio on `Tip` and `Ring` through passive RC low-pass filters + series DC-blocking capacitors.
2. **Avoid Phase Cancellation:** Plugging a single 3-conductor balanced TRS-to-TRS or TRS-to-XLR cable into **one** balanced combo input makes the preamp compute `Tip − Ring`, partially cancelling centered audio. Instead, use a **1/4" Stereo TRS → Dual 1/4" Mono TS Insert / Y-Cable** into Saffire Inputs 1 & 2 (or a single 1/4" TS guitar cable into the center combo hole with **`Inst` ON**).
3. **Phantom Power (`+48V`):** Keep `48V` **OFF** when using TRS-to-XLR adapters (note: on Neutrik combo jacks, the inner 1/4" TRS hole never carries `+48V`, only the outer 3 XLR pins do, and the MegaWing's series capacitors block steady DC).

---

## 5. Future Work & Project Plans

### Plan 1: True Balanced Differential Audio Outputs (`+6 dB`, Zero Hum)
Because each 1/4" TRS jack already has independent RC low-pass filters and DC-blocking caps on Tip and Ring:
* **Software-Only Path (No FPGA Recompile):** Flash `-Circuit vanilla` (`ZPUino_2`), attach ZPUino's internal dual 16-bit `SigmaDelta` DAC to `WING_BL1` (Tip = `Hot +`) and `WING_BL0` (Ring = `Cold −`), and output complementary samples (`cold = 65535 - hot`) from a C++ timer ISR.
* **1-Line VHDL Path (Keeps Hardware SID + YM2149):** Install Xilinx ISE 14.7 (Win10/11 Linux VM edition), open `MISC_zpuino_sa_splitter4.vhd`, invert Ring outputs (`out1 <= not in1; out3 <= not in1;`), and re-synthesize `Papilio_Pro.sch`. Inverting a 1-bit Sigma-Delta PDM stream produces the exact inverted analog waveform (`Hot` on Tip, `Cold` on Ring), turning **Audio Jack 1** and **Audio Jack 2** into true differential balanced TRS outputs!

### Plan 2: Hybrid Raspberry Pi 4/5 + Papilio Pro Guitar Pedalboard & Synth Rig
Use a spare **Raspberry Pi 4 or Pi 5** for heavy 24-bit guitar amp/distortion DSP while the **Papilio Pro + RetroCade** acts as the physical stompbox controller, display, and hardware chiptune synth co-processor:

```text
  [Electric Guitar] ──► Saffire 6 Input 1 (Inst ON) ◄──► [Raspberry Pi 4 / Pi 5]
                                                          │  • Patchbox OS + MODEP / NeuralPi / Guitarix
  [RetroCade Audio 1] ─► Saffire 6 Input 2                │  • Guitar-to-MIDI pitch tracking
         ▲                                                ▼
         │              Mini-USB (/dev/ttyUSB1 @ 115200) or 5-Pin DIN MIDI
  [Papilio Pro LX9 + RetroCade MegaWing] ◄────────────────┘
    • Slot 14 C64 SID + Slot 13 YM2149 (layered synth / sub-octave fuzz)
    • Analog 1 & 2 Headers: up to 16x B10K Pots & TRS Expression/Wah Pedals (ADC088S102)
    • Wing A (WA0..WA15):   up to 16x Momentary Soft-Touch Stomp Footswitches
    • 16x2 LCD:             live patch name, parameter bars, tap-tempo BPM & chromatic tuner
```

* **Next Software Deliverable to Write:**
  1. `sketches/pedalboard_midi_controller/pedalboard_midi_controller.cpp` — Dual-MIDI ZPUino 2.0 firmware listening simultaneously on 5-pin DIN `MIDI IN` (`Slot 11` @ `31250` baud) and USB-Serial (`COM5` / `/dev/ttyUSB1` @ `115200` baud) to play polyphonic SID + YM2149 voices, while polling all 16 `ADC088S102` analog knob channels (with hysteresis smoothing) + `Wing A` stomp switches to emit standard MIDI CC / Program Change messages and render SysEx/serial patch text on the 16×2 LCD.
  2. `tools/pi_usb_midi_bridge.py` — Lightweight Python daemon (`mido` + `python-rtmidi` + `pyserial`) for Raspberry Pi / Windows PC exposing the Papilio as a native ALSA / CoreMIDI / Windows virtual MIDI port.

### Plan 3: Standalone FPGA Distortion / Bitcrusher Experiments
* **Zero-Codec Lo-Fi 8-Bit Fuzz / Wavefolder:** Build a 3-part `1.65V` DC mid-rail bias network on a breadboard (`2× 10 kΩ` voltage divider between `3.3V` and `GND` + `1 µF` input coupling cap) feeding `Analog 1` Channel 0 (`ADC088S102`). Bump `SPIADC.cpp` from `SPI_CLOCK_DIV1024` to `SPI_CLOCK_DIV8` (12 MHz SPI clock), sample audio in a ~25–32 kHz Timer0 ISR, apply waveshaping / bitcrushing / SID ring-mod in C++, and write 16-bit output samples straight to `REGISTER(IO_SLOT(5), 1)`.
* **24-Bit Studio-Grade FPGA Distortion:** Plug a **$6–$15 I2S ADC+DAC module** (`Digilent Pmod I2S2` or `PCM1808 + PCM5102A`) into the unused **16-pin `Wing A` header** and use the Spartan-6 LX9's **16× `DSP48A1` hardware multipliers** at 96 MHz for sub-50 µs latency oversampled non-linear waveshaping and biquad cab filtering.

### Plan 4: Kid Playbook Extensions
* Add `sketches/stage3_chiptune_sequencer/` implementing Stage 3 of `papilio_pro_retrocade_kid_playbook.md` (multi-voice YM2149 + SID arcade melody sequencer with live joystick tempo & filter-cutoff bending).
* If raw Verilog/SystemVerilog hardware design becomes a future goal for teaching, consider pairing this setup with a ~$20 **Tang Nano 9K** or **iCEBreaker (iCE40)** so kids get the same instant 2-second open-source `yosys` + `nextpnr` VS Code workflow for HDL that `papilio.ps1` now provides for C++ sketches on the Papilio Pro.