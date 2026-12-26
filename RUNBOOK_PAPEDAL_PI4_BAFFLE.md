# `papedal` Bring-Up Runbook: Akai MPK mini + Raspberry Pi 4 + Baffle + Papilio Pro RetroCade

End-to-end hardware, OS, MIDI, DSP, and custom FPGA RTL runbook for turning a **Raspberry Pi 4**, an **Akai MPK mini**, and a **Papilio Pro LX9 (`XC6SLX9`) + RetroCade MegaWing** into a self-contained **Baffle-assisted FPGA synth & custom-circuit development box** (`papedal`).

---

## 1. Target System Architecture

```text
┌────────────────────────┐
│     Akai MPK mini      │  25 keys (velocity), 8 drum pads, 8 Q-Link CC knobs,
│   (USB Class-MIDI)     │  arpeggiator + X/Y pitch/mod joystick
└───────────┬────────────┘
            │ USB 2.0 (VID 09e8)
            ▼
┌──────────────────────────────────────────────────────────────────────────────┐
│                     Raspberry Pi 4 (Debian 12/13 arm64)                      │
│                      USB Hub + MIDI Router + Baffle Box                      │
│                                                                              │
│  • Storage        ──► microSD (mmcblk0, 0 mA USB!) or USB 3.0 SSD (/dev/sda) │
│  • USB 2.0 Port 1 ──► Akai MPK mini (ALSA RawMIDI / Seq client)              │
│  • USB 2.0 Port 2 ──► Papilio Pro Mini-USB (FTDI FT2232D VID 0403:6010)      │
│       ├─ Interface 0 (Channel A): MPSSE JTAG ──► openFPGALoader (.bit flash) │
│       └─ Interface 1 (Channel B): /dev/papilio-tty                           │
│            • Runtime: 115,200 baud low-latency MIDI + telemetry stream       │
│            • Upload : 1,000,000 baud ZPUino SDRAM sketch loader (<1 sec)     │
│                                                                              │
│  • Services on Pi 4:                                                         │
│       1. papedal-midi-bridge.service  (ALSA MPK mini ◄──► /dev/papilio-tty)  │
│       2. baffle-appliance.service     (http://baffle.local:8080 + vault)     │
│       3. Interactive `baffle --code-mode -C ~/papedal` dev harness           │
└───────────┬──────────────────────────────────────────────────────────────────┘
            │ Mini-USB (JTAG + 115200/1M UART) + optional Wing A GPIO/SPI/I2S
            ▼
┌──────────────────────────────────────────────────────────────────────────────┐
│           Papilio Pro v1.3 (Spartan-6 XC6SLX9-2TQG144C + 8MB SDRAM)          │
│                           + RetroCade MegaWing                               │
│                                                                              │
│  • Stock / Hybrid SoC Mode (ZPUino 2.0 @ 96 MHz, Board ID 0xB4041700):       │
│      - Slot 14: MOS 6581 SID (3 voices + resonant LP/BP/HP filter)           │
│      - Slot 13: Yamaha YM2149 (3 square voices + noise + envelope)           │
│      - Slot 5 : 16-bit raw PCM DSP passthrough into hardware mixer           │
│      - Slot 6/8: 2× ADC088S102 (16× 1 MSPS analog pots / expression / audio) │
│      - Slot 11: 5-pin DIN MIDI IN/OUT @ 31,250 baud                          │
│      - Slots 9,10,12,15: FREE Wishbone slots for custom VHDL/Verilog DSP!    │
│  • Bare-Metal RTL Mode (Pure Verilog/VHDL @ 32 MHz P94 -> PLL):              │
│      - Custom polyphonic DSP / effects -> 18-bit Sigma-Delta DAC             │
│  • Physical I/O:                                                             │
│      - Audio Jack 1 (P97 Tip / P99 Ring) & Jack 2 (P87 Tip / P92 Ring)       │
│      - 16×2 LCD + 5-way joystick + MicroSD + 16× free 3.3V GPIOs (Wing A)    │
└───────────┬──────────────────────────────────────────────────────────────────┘
            │ 1/4" TRS -> Dual 1/4" Mono TS Y-Cable (avoid balanced TRS-to-XLR!)
            ▼
   Powered Monitors / Headphones / USB Audio Interface (e.g. Saffire 6 -> Pi 4)
```

---

## 2. Phase 0: Publishing `papillo/` to GitHub as `papedal`

Before cloning onto the Pi 4, initialize `G:\dfstar\papillo` as the standalone `papedal` repository. `.gitignore` excludes `.build/` artifacts and the 4,628-file legacy `DesignLab-DesignLab_1.0.8/` tree so the repository stays lean and fast to clone on the Pi.

From your Windows workstation (`PowerShell`):

```powershell
cd G:\dfstar\papillo

# Verify .build/ and DesignLab-DesignLab_1.0.8/ are ignored before staging
git init -b main
git status

git add .gitignore RUNBOOK_PAPEDAL_PI4_BAFFLE.md HANDOFF_PAPILIO_RETROCADE_MODERN_WORKFLOW.md `
        papilio_pro_retrocade_kid_playbook.md papilio.ps1 build_designlab_win10.ps1 `
        test_papilio_jtag.ps1 .vscode sketches

git commit -m "Initial papedal bring-up toolkit, sketches, and Pi4+Baffle runbook"
git remote add origin git@github.com:<YOUR_GITHUB_USER>/papedal.git
git push -u origin main
```

*(Keep a backup copy of the 340 KB ZPUino 2.0 RetroCade bitstream `C:\DesignLab\examples\Audio_RetroCade_Synth\circuit\LX9\papilio_pro.bit` and `bscan_spi_lx9.bit` in a GitHub Release or `bitstreams/` folder on `papedal` so the Pi 4 can re-flash SPI Flash without needing `C:\DesignLab`.)*

---

## 3. Phase 1: Raspberry Pi 4 Hardware, USB Power Budget & OS Bring-Up

### 3.1 USB Hub Topology & Current Budget on Pi 4 (microSD vs. USB SSD)
The Raspberry Pi 4 shares a **1.2 A (6 W) total downstream USB VBUS limit** across all four USB-A ports. You can boot from **either a microSD card (`mmcblk0`) or a USB 3.0 SSD (`/dev/sda`)**:

* **Booting from microSD (32 GB+ `A2` or `High Endurance` card):** Totally supported by `baffle` (`install-pi-appliance.sh` detects `mmcblk` and simply logs an informational note). **Big upside for a synth rig:** microSD uses the dedicated SDIO bus, freeing **`350–650 mA` of USB VBUS budget** so the Akai MPK mini + Papilio Pro + a bus-powered USB audio interface can all plug straight into the Pi 4 with zero external powered hub!
* **Booting from USB 3.0 SSD:** Best if running 24/7 heavy logging or `box64` Xilinx ISE disk swap, at the cost of `350–650 mA` on the USB rail.

| USB Port | Device | Typical Draw | Notes |
| :--- | :--- | :---: | :--- |
| **microSD Slot** *(or USB 3.0 #1)* | **32 GB+ A2 / High-Endurance microSD** *(or USB 3.0 SSD)* | `0 mA USB` *(or `350–650 mA`)* | microSD leaves the full `1.2 A` USB budget free for MIDI + FPGA + USB audio! |
| **USB 3.0 (Blue #2)** | *(Optional)* USB Audio Interface | `250–450 mA` | Bus-powered 2-ch interface fits comfortably inside `1.2 A` when booting from microSD. |
| **USB 2.0 (Black #1)** | **Akai MPK mini** | `~100 mA` | Bus-powered USB Class-Compliant MIDI controller. |
| **USB 2.0 (Black #2)** | **Papilio Pro + RetroCade** | `~180–250 mA` | Mini-USB (data-capable!). Verify Papilio power jumper bridges the **USB** side; **solid RED power LED** = healthy 5V/3.3V/1.2V rails. |

> **Power Rule:** Use an official **5.1 V / 3.0 A USB-C PSU** on the Pi 4. Check `vcgencmd get_throttled` after plugging everything in — it must return `throttled=0x0`.

#### Optional microSD Wear-Hardening (Recommended when booting Pi 4 off SD)
Keep compiler intermediates, Verilator sims, and volatile logs in RAM (`tmpfs` + `zram`) instead of hammering flash cells:

```bash
# Disable disk swap file and use compressed RAM swap (zram) instead
sudo dphys-swapfile swapoff && sudo dphys-swapfile uninstall || true
sudo apt-get install -y zram-tools

# Mount /tmp and compiler build scratch in RAM, and cap systemd journal disk writes
grep -q ' /tmp tmpfs' /etc/fstab || echo 'tmpfs /tmp tmpfs defaults,noatime,nosuid,nodev,size=512M 0 0' | sudo tee -a /etc/fstab
sudo mkdir -p /etc/systemd/journald.conf.d
printf '[Journal]\nStorage=volatile\nRuntimeMaxUse=64M\n' | sudo tee /etc/systemd/journald.conf.d/ram.conf
sudo systemctl restart systemd-journald
```
*(Note: The **RetroCade MegaWing also has its own onboard MicroSD slot** wired to Spartan-6 pins `WC10..WC13` / `P126, P127, P131, P132`! Format a second `<32 GB` card as **FAT32 (MBR)** to feed `.mod`, `.ymd`, `.sid` tracks, wavetables, or custom DSP LUTs straight into the FPGA over SPI.)*

### 3.2 Flash OS & Install `baffle` on the Pi 4
1. Flash **Raspberry Pi OS Lite (64-bit / `arm64`, Debian 12 Bookworm or Debian 13 Trixie)** to your **microSD card** (or USB 3.0 SSD) via Raspberry Pi Imager (set hostname `papedal`, enable SSH with your public key).
2. Boot the Pi 4, SSH in, and install **Baffle** (its installer auto-detects `PI_TIER="pi4"`, configures Node.js 22 LTS `arm64`, `MemoryMax=1024M` on 4 GB / `2048M` on 8 GB, skips heavy Chromium by default to leave full RAM/CPU headroom for audio/FPGA tools, and sets up `/var/lib/baffle` encrypted vault):

```bash
# On the Raspberry Pi 4
sudo apt-get update && sudo apt-get install -y git build-essential pkg-config \
  alsa-utils libasound2-dev libftdi1-2 libftdi1-dev libusb-1.0-0-dev \
  openfpgaloader python3-venv python3-pip python3-serial screen jq

# Clone baffle & papedal
git clone <YOUR_BAFFLE_REPO_URL> ~/baffle
git clone git@github.com:<YOUR_GITHUB_USER>/papedal.git ~/papedal

# Install Baffle appliance + CLI globally
cd ~/baffle
sudo bash ./scripts/install-pi-appliance.sh --hostname papedal --port 8080
sudo ln -sf /opt/baffle/bin/baffle.js /usr/local/bin/baffle

# Verify Baffle health
baffle doctor
```

3. Claim the box once from your browser at `http://papedal.local:8080/` (sets your Argon2id vault passphrase and provider/ZDR key in RAM) or run `baffle --code-mode -C ~/papedal` directly over SSH during interactive FPGA/synth coding sessions.

### 3.3 Deterministic `udev` Rules (Critical: Prevent Linux from Breaking JTAG)
On Linux, plugging in the Papilio Pro's **FT2232D (`0403:6010`)** causes `ftdi_sio` to bind **both** Channel A (`/dev/ttyUSB0`, JTAG) and Channel B (`/dev/ttyUSB1`, ZPUino UART), and `ModemManager` / `brltty` may probe the ports with AT/braille commands at boot.

Remove `brltty` if present and install `/etc/udev/rules.d/99-papedal.rules` so:
- `ModemManager` ignores the Papilio Pro completely.
- **Interface 00 (Channel A)** automatically unbinds from `ftdi_sio`, leaving MPSSE JTAG unlocked for `openFPGALoader`.
- **Interface 01 (Channel B)** gets a fixed symlink `/dev/papilio-tty` with `0660` permissions for your user and the `audio`/`dialout` groups.

```bash
sudo apt-get purge -y brltty || true
sudo usermod -aG dialout,audio,plugdev "$USER"

sudo tee /etc/udev/rules.d/99-papedal.rules >/dev/null <<'EOF'
# Papilio Pro FT2232D (0403:6010) — block ModemManager probes
ATTRS{idVendor}=="0403", ATTRS{idProduct}=="6010", ENV{ID_MM_DEVICE_IGNORE}="1", ENV{ID_MM_PORT_IGNORE}="1", MODE="0660", GROUP="plugdev"

# Channel A (bInterfaceNumber == 00) is dedicated to MPSSE JTAG — unbind ftdi_sio VCP!
SUBSYSTEM=="usb", DRIVER=="ftdi_sio", ATTRS{idVendor}=="0403", ATTRS{idProduct}=="6010", ATTR{bInterfaceNumber}=="00", RUN+="/bin/sh -c 'echo -n %k > /sys/bus/usb/drivers/ftdi_sio/unbind || true'"

# Channel B (bInterfaceNumber == 01) is ZPUino Serial (1M upload + 115200 MIDI/Monitor, 1ms FTDI latency)
SUBSYSTEM=="tty", ATTRS{idVendor}=="0403", ATTRS{idProduct}=="6010", ENV{ID_USB_INTERFACE_NUM}=="01", SYMLINK+="papilio-tty", MODE="0660", GROUP="dialout", RUN+="/bin/sh -c 'echo 1 > /sys/bus/usb-serial/devices/%k/latency_timer || true'"

# Akai MPK mini (VID 09e8) — ensure low-latency audio group access
SUBSYSTEM=="usb", ATTRS{idVendor}=="09e8", MODE="0660", GROUP="audio"
EOF

sudo udevadm control --reload-rules
sudo udevadm trigger
```

Unplug and replug both the **Akai MPK mini** and **Papilio Pro**, then verify:

```bash
ls -l /dev/papilio-tty          # -> ttyUSB0 or ttyUSB1 (Channel B only!)
aconnect -l                     # -> must list 'MPK mini' ALSA MIDI client
openFPGALoader --detect         # -> must detect Xilinx Spartan-6 XC6SLX9 (IDCODE 0x24001093)
```

---

## 4. Phase 2: Akai MPK mini $\rightarrow$ Pi 4 $\rightarrow$ RetroCade Low-Latency MIDI Pipeline

### 4.1 Verify Akai MPK mini Events on Pi 4
Run `aseqdump` and press keys, hit pads, and twist the 8 knobs on the MPK mini:

```bash
aseqdump -p "MPK mini"
```

Default MPK mini layout (customizable via Akai Editor or mapped directly in the Pi bridge / ZPUino firmware):
- **25 Keys + Pitch/Mod Joystick:** Channel `1` (`Note On/Off`, `Pitch Bend` or `CC 1/2`)
- **8 Backlit Drum Pads (Bank A/B):** Channel `10` (or Channel `1` notes `36..51` + `CC` / `Program Change` modes)
- **8 Q-Link Knobs (`K1..K8`):** Default `CC 1..8` (or `CC 70..77`)

### 4.2 Dual-MIDI ZPUino 2.0 Firmware Requirement (`115200` USB + `31250` 5-Pin DIN)
DesignLab's stock `MIDI.h` (`v4.2`) defaults to `BaudRate = 31250` and `Use1ByteParsing = true`. When streaming real-time chords + knob sweeps from the Pi 4 over `/dev/papilio-tty` (`FT2232D` Channel B), override `MidiSettings` to **`115200` baud** with **`Use1ByteParsing = false`** (drains complete 3-byte MIDI packets per `loop()` pass) while keeping a second instance on **Wishbone Slot 11** (`31250` baud) for physical 5-pin DIN MIDI gear:

```cpp
// sketches/papedal_synth/papedal_synth.cpp
#include <Arduino.h>
#include <LiquidCrystal.h>
#include <YM2149.h>
#include <SID.h>
#include <MIDI.h>

// Wishbone Slot 11 = RetroCade 5-pin DIN MIDI UART
HardwareSerial DinSerial(11);

struct UsbMidiSettings : public midi::DefaultSettings {
  static const long BaudRate = 115200;
  static const bool Use1ByteParsing = false;
  static const bool UseRunningStatus = false;
};

struct DinMidiSettings : public midi::DefaultSettings {
  static const long BaudRate = 31250;
  static const bool Use1ByteParsing = false;
};

MIDI_CREATE_CUSTOM_INSTANCE(HardwareSerial, Serial,    usbMidi, UsbMidiSettings);
MIDI_CREATE_CUSTOM_INSTANCE(HardwareSerial, DinSerial, dinMidi, DinMidiSettings);
```

### 4.3 Recommended MPK mini $\rightarrow$ RetroCade Voice & CC Map

| MPK mini Control | MIDI Input | RetroCade FPGA Hardware Target |
| :--- | :--- | :--- |
| **Keys (Poly / Split / Layer)** | Ch `1` Notes | **3-voice SID 6581** (`Slot 14` V1–V3 round-robin) + optional **YM2149** (`Slot 13` V1–V3) sub-octave layer |
| **Pads 1–4** | Ch `10` (or Pad Notes) | **YM2149 Noise + Envelope** chiptune percussion / arpeggio triggers |
| **Pads 5–8 (`PROG CHANGE`)** | Program Change `0..7` | Switch active patch (C64 Lead, PWM Bass, SID RingMod, YM Chip Arp, Slot-5 Bitcrusher) + update 16×2 LCD |
| **Knob K1 (`CC 1` / `CC 74`)** | Control Change | **SID 11-bit Resonant Filter Cutoff** |
| **Knob K2 (`CC 2` / `CC 71`)** | Control Change | **SID Filter Resonance** + LP/BP/HP mode |
| **Knob K3 (`CC 3` / `CC 73`)** | Control Change | **SID Pulse Width (PWM duty)** |
| **Knob K4–K7 (`CC 4..7`)** | Control Change | **SID ADSR Envelope** (Attack, Decay, Sustain, Release) |
| **Knob K8 (`CC 8` / `CC 91`)** | Control Change | **Custom FPGA DSP Wet/Dry or Drive** (Wishbone Slot 5 / Slot 9) |

### 4.4 Pi 4 Low-Latency USB-MIDI $\leftrightarrow$ Papilio Bridge (`tools/pi_midi_bridge.py`)
Create a lightweight Python bridge on the Pi 4 that auto-connects to the **Akai MPK mini** via ALSA (`python-rtmidi` + `mido`) and forwards raw 3-byte MIDI packets over `/dev/papilio-tty` at `115200` baud (`< 1.2 ms` wire latency), **automatically releasing the serial port** whenever an upload lockfile (`/tmp/papilio-upload.lock`) is present so sketch uploads at `1,000,000` baud never collide with MIDI streaming:

```bash
mkdir -p ~/papedal/tools
python3 -m venv ~/papedal/.venv
~/papedal/.venv/bin/pip install mido python-rtmidi pyserial
```

```python
#!/usr/bin/env python3
"""~/papedal/tools/pi_midi_bridge.py
Bridges Akai MPK mini (ALSA USB-MIDI) <-> Papilio Pro (/dev/papilio-tty @ 115200).
Yields /dev/papilio-tty cleanly whenever /tmp/papilio-upload.lock exists.
"""
import os
import time
import mido
import serial

SERIAL_DEV = os.environ.get("PAPILIO_TTY", "/dev/papilio-tty")
BAUD = int(os.environ.get("PAPILIO_MIDI_BAUD", "115200"))
MIDI_MATCH = os.environ.get("MIDI_DEVICE_MATCH", "MPK mini")
LOCK_PATH = "/tmp/papilio-upload.lock"

def find_midi_input():
    for name in mido.get_input_names():
        if MIDI_MATCH.lower() in name.lower():
            return name
    return None

def main():
    print(f"[papedal-bridge] watching for '{MIDI_MATCH}' -> {SERIAL_DEV} @ {BAUD}")
    while True:
        if os.path.exists(LOCK_PATH):
            time.sleep(0.25)
            continue
        port_name = find_midi_input()
        if not port_name or not os.path.exists(SERIAL_DEV):
            time.sleep(1.0)
            continue
        try:
            with serial.Serial(SERIAL_DEV, BAUD, timeout=0.005, write_timeout=0.05) as ser, \
                 mido.open_input(port_name) as midi_in:
                # Set FTDI low-latency timer if sysfs node is writable
                print(f"[papedal-bridge] LIVE: {port_name} -> {SERIAL_DEV}")
                while not os.path.exists(LOCK_PATH):
                    for msg in midi_in.iter_pending():
                        if msg.type != "clock":
                            ser.write(msg.bytes())
                    # Drain any diagnostic/MIDI-out lines or bytes from Papilio
                    if ser.in_waiting:
                        _ = ser.read(ser.in_waiting)
                    time.sleep(0.0005)
        except Exception as exc:
            print(f"[papedal-bridge] reconnecting after: {exc}")
            time.sleep(1.0)

if __name__ == "__main__":
    main()
```

Drop FTDI USB bulk latency from the Linux default `16 ms` down to **`1 ms`** and run the bridge under `systemd`:

```bash
# Reduce FTDI serial latency timer to 1ms via udev or runtime sysfs
for f in /sys/bus/usb-serial/devices/*/latency_timer; do
  [ -f "$f" ] && echo 1 | sudo tee "$f"
done

sudo tee /etc/systemd/system/papedal-midi-bridge.service >/dev/null <<EOF
[Unit]
Description=Papedal Akai MPK mini to Papilio RetroCade MIDI Bridge
After=network.target sound.target

[Service]
Type=simple
User=$USER
Group=audio
SupplementaryGroups=dialout
ExecStart=/home/$USER/papedal/.venv/bin/python /home/$USER/papedal/tools/pi_midi_bridge.py
Restart=always
RestartSec=1

[Install]
WantedBy=multi-user.target
EOF

sudo systemctl daemon-reload
sudo systemctl enable --now papedal-midi-bridge.service
```

---

## 5. Phase 3: FPGA Bitstream Flashing & ZPUino Sketch Iteration on Pi 4

### 5.1 Flashing `.bit` Circuits directly from the Pi 4 (`openFPGALoader`)
Because `99-papedal.rules` unbinds `ftdi_sio` from FT2232D Channel A, the Pi 4 can flash **any** Spartan-6 `.bit` file—either temporarily to FPGA SRAM (`< 1.5 sec`, zero flash wear, reverts to RetroCade on power cycle!) or permanently to the 64 Mbit Macronix SPI Flash (`~12 sec`):

```bash
# Fast non-destructive test: load custom circuit directly into Spartan-6 SRAM (<1.5s)
openFPGALoader -b papilio_pro path/to/custom_dsp.bit

# Permanent flash: write ZPUino 2.0 RetroCade (340 KB, Board ID 0xB4041700) to SPI Flash
openFPGALoader -b papilio_pro -f bitstreams/zpuino2_retrocade_lx9.bit
```

> **Board ID Sanity Check:** Always use the **340 KB ZPUino 2.0** RetroCade bitstream (`0xB4041700`), *not* the legacy 3 MB ZPUino 1.0 factory demo (`0xA4041700`), when uploading compiled ZPUino 2.0 C++ sketches.

### 5.2 Compiling & Uploading ZPUino C++ Sketches (`< 2 sec` SDRAM Loop)
`zpu-elf-gcc` / `zpuinoprogrammer` in DesignLab were shipped as 32-bit x86 binaries. You have two clean options for ZPUino C++ firmware on the Pi 4:

1. **Native / `box86` on Pi 4 (Self-Contained Box):**
   - Build `zpuinoprogrammer` natively on `arm64` from GadgetFactory's C source (`gcc -O2 zpuinoprogrammer/*.c -o /usr/local/bin/zpuinoprogrammer`), or wrap the ZPUino UART bootloader protocol in 80 lines of Python (`1,000,000` baud HDLC frame upload into SDRAM).
   - Run `zpu-elf-gcc` either natively (cross-built from `alvieboy/zpu-toolchain`) or under `box86` (`armhf` binfmt), wrapping uploads with `/tmp/papilio-upload.lock`:
     ```bash
     touch /tmp/papilio-upload.lock
     sleep 0.3
     zpuinoprogrammer -s 1000000 -R -U -d /dev/papilio-tty -b .build/papedal_synth/papedal_synth.bin
     rm -f /tmp/papilio-upload.lock
     ```
2. **Workstation Build $\rightarrow$ Pi 4 Flash (`papilio.ps1 build` + `scp`):**
   - Run `.\papilio.ps1 build .\sketches\papedal_synth` on Windows (`< 1s`, uses the pure-.NET ELF32 extractor) and push `.bin` / `.bit` to the Pi 4 over SSH.

---

## 6. Phase 4: RetroCade Audio Cabling, Gain Staging & Real-Time C++ DSP

### 6.1 Do NOT Plug a Single TRS Balanced Cable into One Combo Input!
Both 1/4" jacks on the RetroCade MegaWing (**Audio Jack 1** and **Audio Jack 2**) output **unbalanced dual-mono stereo** (`Tip` and `Ring` carry identical in-phase signals through passive RC low-pass filters + DC-blocking caps):
- **Wrong:** 1/4" TRS $\rightarrow$ single balanced TRS/XLR preamp input. The differential amp computes `Tip - Ring ≈ 0`, causing severe volume loss and phase-cancelled thin audio.
- **Right:** Use a **1/4" Stereo TRS $\rightarrow$ Dual 1/4" Mono TS Insert (Y) Cable** (plugging `Tip` TS into Line In 1, or `Tip`+`Ring` into stereo L/R), **or** use a standard **1/4" Mono TS instrument cable** straight into a Hi-Z / Line input with `+48V` Phantom Power **OFF**.
- **Bonus True-Balanced FPGA Mod (`+6 dB`, zero ground-loop hum):** When synthesizing custom circuits, invert the 1-bit Sigma-Delta PDM bitstream on the `Ring` pin (`audio1_ring <= not pdm_out; audio1_tip <= pdm_out;`). Because PDM is 1-bit density modulated, logical `NOT` produces the exact complementary analog waveform after the MegaWing's independent Tip/Ring RC filters—turning both 1/4" jacks into **true differential balanced TRS outputs**!

### 6.2 Real-Time C++ Audio DSP via Wishbone Slot 5 (Zero FPGA Recompile)
In the stock ZPUino 2.0 RetroCade bitstream, **Wishbone Slot 5** (`AUDIO_zpuino_wb_passthrough`) feeds raw 16-bit PCM directly into the FPGA hardware mixer alongside the SID and YM2149:

```cpp
// Write an unsigned/offset-binary 16-bit sample directly into the FPGA audio mixer:
REGISTER(IO_SLOT(5), 1) = sample16;
```

Drive `TMR0CMP = (CLK_FREQ / 32000) - 1` (`32 kHz` Timer0 ISR at `96 MHz`) to generate custom wavetables, FM operators, bitcrushed delays, or sample external audio/CV via the two onboard **`ADC088S102` 1 MSPS SPI ADCs** (`Analog 1` on `Slot 8`, `CS = WING_C_9`; `Analog 2` on `Slot 6`, `CS = WING_C_5` — set SPI divider to `SPI_CLOCK_DIV8` = 12 MHz instead of DesignLab's slow `DIV1024`).

---

## 7. Phase 5: Instantiating Custom FPGA Circuits on Spartan-6 (`XC6SLX9`)

When you outgrow soft-CPU C++ sketches and want **true parallel hardware DSP** (zero-jitter polyphonic oscillators, multi-tap comb/allpass reverbs, oversampled wavefolders, CORDIC phase vocoders, or external 24-bit I2S codecs on Wing A), use one of two architectures.

### 7.1 Crucial Pinout Trap: `board_papilio_pro.h` Macros vs. Physical `XC6SLX9-2TQG144C` Pads
> **READ BEFORE WRITING `.ucf` FILES:** Inside `board_papilio_pro.h`, ZPUino defines legacy symbol names like `#define WING_B_0 FPGA_PIN_P85` (`16`) copied from the older Spartan-3E Papilio One. Those numbers (`0..47`) are **ZPUino internal GPIO mux indices**, **NOT** the physical `TQG144` package pins on the Papilio Pro PCB! When writing Xilinx `.ucf` constraints for custom VHDL/Verilog circuits, **always use the physical Spartan-6 LX9 `TQG144` pad locations below.**

### 7.2 Verified Papilio Pro v1.3 + RetroCade MegaWing `.ucf` Pin Reference (`XC6SLX9-2TQG144C`)

```ucf
# === System Clock & USB-UART (FT2232D Channel B) ===
NET "clk_32mhz"       LOC = "P94"  | IOSTANDARD = LVTTL | PERIOD = 31.25 ns;
NET "usb_rx"          LOC = "P101" | IOSTANDARD = LVTTL; # FT2232D B TX -> FPGA RX (MPK mini MIDI @ 115200!)
NET "usb_tx"          LOC = "P105" | IOSTANDARD = LVTTL | DRIVE = 8 | SLEW = FAST;
NET "led_green"       LOC = "P112" | IOSTANDARD = LVTTL; # User LED (Red LED is hardwired 3.3V power)

# === RetroCade Audio Jacks (1-bit Sigma-Delta PDM -> onboard RC LPF + DC cap) ===
NET "audio1_right"    LOC = "P99"  | IOSTANDARD = LVTTL | SLEW = FAST | DRIVE = 16; # WBL0 (Jack 1 Ring)
NET "audio1_left"     LOC = "P97"  | IOSTANDARD = LVTTL | SLEW = FAST | DRIVE = 16; # WBL1 (Jack 1 Tip)
NET "audio2_left"     LOC = "P92"  | IOSTANDARD = LVTTL | SLEW = FAST | DRIVE = 16; # WBL2 (Jack 2 Ring)
NET "audio2_right"    LOC = "P87"  | IOSTANDARD = LVTTL | SLEW = FAST | DRIVE = 16; # WBL3 (Jack 2 Tip)

# === RetroCade 5-Pin DIN MIDI (Opto-isolated, 31250 baud) ===
NET "midi_din_tx"     LOC = "P114" | IOSTANDARD = LVTTL; # WC0
NET "midi_din_rx"     LOC = "P115" | IOSTANDARD = LVTTL | PULLUP; # WC1

# === RetroCade 5-Way Mini-Joystick (Active-LOW) ===
NET "joy_right"       LOC = "P59"  | IOSTANDARD = LVTTL | PULLUP; # WB11
NET "joy_left"        LOC = "P57"  | IOSTANDARD = LVTTL | PULLUP; # WB12
NET "joy_down"        LOC = "P55"  | IOSTANDARD = LVTTL | PULLUP; # WB13
NET "joy_up"          LOC = "P50"  | IOSTANDARD = LVTTL | PULLUP; # WB14
NET "joy_select"      LOC = "P47"  | IOSTANDARD = LVTTL | PULLUP; # WB15

# === RetroCade 16x2 Character LCD ===
NET "lcd_db7"         LOC = "P84"  | IOSTANDARD = LVTTL; # WB4
NET "lcd_db6"         LOC = "P82"  | IOSTANDARD = LVTTL; # WB5
NET "lcd_db5"         LOC = "P80"  | IOSTANDARD = LVTTL; # WB6
NET "lcd_db4"         LOC = "P78"  | IOSTANDARD = LVTTL; # WB7
NET "lcd_e"           LOC = "P74"  | IOSTANDARD = LVTTL; # WB8
NET "lcd_rw"          LOC = "P95"  | IOSTANDARD = LVTTL; # WB9
NET "lcd_rs"          LOC = "P62"  | IOSTANDARD = LVTTL; # WB10
NET "lcd_contrast"    LOC = "P133" | IOSTANDARD = LVTTL; # WC14 (drive LOW for contrast ground ref)

# === RetroCade MicroSD Slot ===
NET "sd_miso"         LOC = "P126" | IOSTANDARD = LVTTL | PULLUP; # WC10
NET "sd_sck"          LOC = "P127" | IOSTANDARD = LVTTL;          # WC11
NET "sd_mosi"         LOC = "P131" | IOSTANDARD = LVTTL;          # WC12
NET "sd_cs"           LOC = "P132" | IOSTANDARD = LVTTL;          # WC13

# === Wing A (WA0..WA15): 16x FREE 3.3V FPGA Pins (I2S Codec / Stomp Switches / Pi SPI Bus!) ===
# WA0=P48, WA1=P51, WA2=P56, WA3=P58, WA4=P61, WA5=P66, WA6=P67, WA7=P75,
# WA8=P79, WA9=P81, WA10=P83, WA11=P85, WA12=P88, WA13=P93, WA14=P98, WA15=P100
```

*(Double-check any newly wired `ADC088S102` CS/SCLK/DIN/DOUT `WC2..WC9` pins against `Papilio_Pro_LX9.ucf` in your ISE template before driving outputs, so two outputs never fight on Wing C.)*

### 7.3 Architecture A vs. Architecture B for Custom Circuits

| Feature | **Arch A: Custom Wishbone Peripheral in ZPUino 2.0** | **Arch B: Bare-Metal Verilog/VHDL RTL Core** |
| :--- | :--- | :--- |
| **How it works** | Attach your VHDL/Verilog DSP module to a free Wishbone slot (`IO_SLOT(9)`, `10`, or `12`) + sum its 18-bit audio output into `AUDIO_zpuino_sa_audiomixer`. | Pure RTL top module (`clk_32mhz` $\rightarrow$ `DCM_SP` 96 MHz $\rightarrow$ UART MIDI decoder $\rightarrow$ RTL synth/FX $\rightarrow$ 2nd-order Sigma-Delta DAC). |
| **Pros** | Keep C++ MIDI parsing, 16×2 LCD UI, SmallFS/SD card, and virtual SID + YM2149 chips for free; tweak UI/patch logic in `<2s` via SDRAM upload. | 100% of `XC6SLX9` fabric (`5,720` LUTs, `16× DSP48A1` 18×18 multipliers, `32× 18Kb` BRAMs) available for heavy DSP; deterministic single-cycle latency. |
| **Instant Test** | Flash new SoC `.bit` to SPI Flash (`-f`), iterate C++ in SDRAM. | Load `.bit` straight to FPGA SRAM (`openFPGALoader -b papilio_pro top.bit` in **1.2 seconds**) — power-cycling restores your SPI-flashed RetroCade automatically! |

### 7.4 Minimal Bare-Metal Verilog Skeleton (MPK mini `115200` MIDI $\rightarrow$ Hardware Synth + Balanced PDM DAC)
Drop this into `rtl/papedal_baremetal_top.v` as your `openFPGALoader` SRAM smoke-test circuit—playing the Akai MPK mini immediately drives a hardware phase-accumulator synth with true differential balanced output on Audio Jack 1 and live note activity on the green FPGA LED (`P112`):

```verilog
// rtl/papedal_baremetal_top.v — Spartan-6 LX9 bare-metal MIDI synth smoke test
module papedal_baremetal_top (
    input  wire clk_32mhz,    // P94 (32.000 MHz oscillator)
    input  wire usb_rx,       // P101 (115200 baud MIDI from Pi 4 / MPK mini)
    output wire usb_tx,       // P105
    output wire led_green,    // P112
    output wire audio1_left,  // P97 (Jack 1 Tip  = Hot +)
    output wire audio1_right  // P99 (Jack 1 Ring = Cold - true balanced!)
);
    assign usb_tx = 1'b1;

    // 1. 115200-baud UART RX @ 32 MHz (32,000,000 / 115,200 = 278 clocks/bit)
    localparam CLKS_PER_BIT = 278;
    reg [1:0]  rx_sync = 2'b11;
    always @(posedge clk_32mhz) rx_sync <= {rx_sync[0], usb_rx};

    reg [8:0]  baud_cnt = 0;
    reg [3:0]  bit_idx  = 0;
    reg [7:0]  rx_shift = 0;
    reg        rx_busy  = 0;
    reg        rx_valid = 0;
    reg [7:0]  rx_byte  = 0;

    always @(posedge clk_32mhz) begin
        rx_valid <= 1'b0;
        if (!rx_busy) begin
            if (rx_sync[1] == 1'b0) begin
                rx_busy  <= 1'b1;
                baud_cnt <= CLKS_PER_BIT / 2;
                bit_idx  <= 0;
            end
        end else if (baud_cnt == CLKS_PER_BIT - 1) begin
            baud_cnt <= 0;
            if (bit_idx == 0) begin
                if (rx_sync[1] == 1'b0) bit_idx <= 1;
                else rx_busy <= 1'b0; // false start glitch
            end else if (bit_idx <= 8) begin
                rx_shift[bit_idx - 1] <= rx_sync[1];
                bit_idx <= bit_idx + 1;
            end else begin
                rx_busy  <= 1'b0;
                rx_byte  <= rx_shift;
                rx_valid <= 1'b1;
            end
        end else begin
            baud_cnt <= baud_cnt + 1;
        end
    end

    // 2. Minimal 3-byte MIDI NoteOn/NoteOff + CC74 (filter/timbre) parser
    reg [7:0] status_b = 0, data1_b = 0;
    reg       expect_d2 = 0;
    reg [6:0] active_note = 60;
    reg       gate = 0;
    reg [6:0] pulse_width = 64;

    always @(posedge clk_32mhz) begin
        if (rx_valid) begin
            if (rx_byte[7]) begin
                if (rx_byte < 8'hF8) begin // ignore real-time clock bytes
                    status_b  <= rx_byte;
                    expect_d2 <= 1'b0;
                end
            end else if (!expect_d2) begin
                data1_b   <= rx_byte;
                expect_d2 <= 1'b1;
            end else begin
                expect_d2 <= 1'b0;
                if ((status_b[7:4] == 4'h9) && (rx_byte != 0)) begin
                    active_note <= data1_b[6:0];
                    gate        <= 1'b1;
                end else if ((status_b[7:4] == 4'h8) ||
                            ((status_b[7:4] == 4'h9) && (rx_byte == 0))) begin
                    if (data1_b[6:0] == active_note) gate <= 1'b0;
                end else if ((status_b[7:4] == 4'hB) && (data1_b == 7'd1 || data1_b == 7'd74)) begin
                    pulse_width <= rx_byte[6:0]; // MPK mini Knob K1 sweeps PWM!
                end
            end
        end
    end

    assign led_green = gate;

    // 3. Octave-shifted MIDI note phase-increment LUT (12 notes * 2^(oct))
    reg [23:0] base_inc;
    wire [6:0] n = active_note;
    // Simple 12-TET base table (C8..B8 @ 32 MHz, shifted down by octave)
    reg [3:0]  semitone;
    reg [3:0]  octave;
    always @(*) begin
        // Synthesizable mod-12 / div-12 for 0..127
        octave   = (n >= 108) ? 9 : (n >= 96) ? 8 : (n >= 84) ? 7 :
                   (n >= 72)  ? 6 : (n >= 60) ? 5 : (n >= 48) ? 4 :
                   (n >= 36)  ? 3 : (n >= 24) ? 2 : (n >= 12) ? 1 : 0;
        semitone = n - (octave * 7'd12);
        case (semitone)
            4'd0:  base_inc = 24'd2195296; // C
            4'd1:  base_inc = 24'd2325835; // C#
            4'd2:  base_inc = 24'd2464136; // D
            4'd3:  base_inc = 24'd2610661; // D#
            4'd4:  base_inc = 24'd2765899; // E
            4'd5:  base_inc = 24'd2930368; // F
            4'd6:  base_inc = 24'd3104617; // F#
            4'd7:  base_inc = 24'd3289227; // G
            4'd8:  base_inc = 24'd3484814; // G#
            4'd9:  base_inc = 24'd3692032; // A (440 Hz @ oct 5)
            4'd10: base_inc = 24'd3911572; // A#
            default: base_inc = 24'd4144166; // B
        endcase
    end

    reg [27:0] phase = 0;
    always @(posedge clk_32mhz) phase <= phase + (base_inc >> (9 - octave));

    // Variable-PWM + Saw mix -> 16-bit unsigned sample
    wire pwm_bit = (phase[27:21] > {1'b0, pulse_width[6:1]});
    wire [15:0] raw_wave = (pwm_bit ? 16'hC000 : 16'h4000) + {2'b00, phase[27:14]};
    wire [15:0] sample   = gate ? raw_wave : 16'h8000;

    // 4. 1st-Order 16-bit Sigma-Delta DAC @ 32 MHz (OSR > 700x for 20 kHz audio)
    reg [16:0] sd_acc = 0;
    always @(posedge clk_32mhz) sd_acc <= {1'b0, sd_acc[15:0]} + {1'b0, sample};

    wire pdm = sd_acc[16];
    assign audio1_left  =  pdm; // Tip  (Hot +)
    assign audio1_right = ~pdm; // Ring (Cold - complementary balanced!)
endmodule
```

### 7.5 Synthesis Toolchain Strategy (Spartan-6 + Pi 4 + Baffle)
Xilinx Spartan-6 (`XC6SLX9`) requires **Xilinx ISE 14.7** (`xst` $\rightarrow$ `ngdbuild` $\rightarrow$ `map` $\rightarrow$ `par` $\rightarrow$ `bitgen`), which Xilinx only released for `x86_64` Linux/Windows (Vivado supports 7-Series+ only, and open-source Spartan-6 place-and-route is still experimental):
1. **Recommended Fast Workflow (Headless ISE Container + Pi 4 Hardware Target):**
   - Run **Verilator / Icarus Verilog (`iverilog` + `vvp`) natively on the Pi 4** (`sudo apt-get install verilator iverilog`) so **Baffle** can lint, simulate, and unit-test every custom DSP module in milliseconds right on the Pi.
   - Run headless `x86_64` Xilinx ISE 14.7 (`/opt/Xilinx/14.7/ISE_DS/ISE/bin/lin64/xtclsh build.tcl`) either:
     - inside a Linux Docker container on your Windows/x86 workstation (triggered over SSH from the Pi 4), **or**
     - directly on the Pi 4 via `box64` + an `x86_64` Debian rootfs/container (takes ~45–90 seconds for an LX9 DSP design; requires 4 GB+ Pi 4 with 2 GB swap on the USB SSD).
   - Flash the resulting `.bit` into Spartan-6 SRAM on the Pi 4 in 1.2 seconds:
     ```bash
     sudo systemctl stop papedal-midi-bridge
     openFPGALoader -b papilio_pro build/papedal_baremetal_top.bit
     sudo systemctl start papedal-midi-bridge
     ```

---

## 8. Phase 6: Developing on the Box with `baffle`

With `baffle` installed on the Pi 4 (and optionally connected to an E2EE Modal worker via `baffle --sovereign --modal` or a ZDR OpenRouter/Anthropic key), use `baffle` directly inside `~/papedal`:

```bash
cd ~/papedal
baffle --code-mode --name papedal
```

High-leverage prompts you can run in `baffle` on the Pi 4:
- *"Write a 4-voice polyphonic voice allocator in `sketches/papedal_synth` mapping Akai MPK mini Ch 1 keys across SID V1-V3 + YM2149 bass, Knob K1-K4 to SID cutoff/res/PWM/release, and print active patch + MIDI CC bars on the 16x2 LCD."*
- *"Design a fixed-point Q1.17 Chamberlin State-Variable Filter (LP/BP/HP) in Verilog with Verilator testbench, verify resonance stability at self-oscillation, and wire MPK mini CC 74/71 into `papedal_baremetal_top.v`."*
- *"Add a high-speed SPI link between Pi 4 GPIO (`spidev0.0`) and Papilio Pro `WING_A_0..3` (`P48, P51, P56, P58`) so Baffle can hot-load custom 1024-sample wavetables into Spartan-6 BRAM live while playing."*

---

## 9. Bring-Up Verification & Troubleshooting Checklist

| Symptom | Root Cause | Immediate Fix |
| :--- | :--- | :--- |
| **Papilio Power LED is RED; green LED is off** | **Normal PCB behavior!** Red LED = 3.3V/1.2V power good; green LED (`P112`) is user GPIO `49`. | Drive `P112` / `FPGA_LED_PIN` HIGH in sketch/RTL if you want a visual heartbeat. |
| **`openFPGALoader` fails with `unable to claim usb device` or timeout** | Linux `ftdi_sio` bound `/dev/ttyUSB0` to FT2232D Channel A, or power jumper is set to `EXT` instead of `USB`. | Check `/etc/udev/rules.d/99-papedal.rules` unbinds interface `00`, or run manually: `echo -n "1-1.4:1.0" \| sudo tee /sys/bus/usb/drivers/ftdi_sio/unbind`. Verify power jumper bridges the Mini-USB side. |
| **MPK mini keys light up pads, `aseqdump` shows notes, but no synth sound** | Baud mismatch (`31250` stock `MIDI.h` vs `115200` USB bridge) or `papedal-midi-bridge` yielded for stale lockfile. | Remove `/tmp/papilio-upload.lock`, confirm `UsbMidiSettings::BaudRate = 115200` in sketch/RTL, and plug headphones/TRS-to-dual-TS cable into **Audio Jack 1**. |
| **Audio sounds super quiet, hollow, or phase-cancelled** | Plugged a 3-conductor balanced TRS cable from RetroCade Audio Jack 1 into a single balanced combo input (`Tip - Ring` cancellation). | Use a **1/4" TRS $\rightarrow$ Dual 1/4" Mono TS Y-cable** (or mono TS instrument cable), **or** invert the Ring PDM pin (`~pdm`) in custom RTL for true balanced output. |
| **`Board mismatch! Board is 0xa4041700, sketch is 0xb4041700`** | SPI Flash holds the legacy 2012 ZPUino 1.0 demo bitfile instead of ZPUino 2.0 RetroCade. | Flash the 340 KB ZPUino 2.0 bitfile (`examples/Audio_RetroCade_Synth/circuit/LX9/papilio_pro.bit`) once with `openFPGALoader -b papilio_pro -f` (or `.\papilio.ps1 flash-circuit -Circuit retrocade` on Windows). |
| **16×2 LCD shows solid blocks on Row 1 and blank on Row 2 (and turns off when `LCD Ref: Hi-Z` is clicked)** | `WING_C_14 = LOW (GND)` contrast & 5V power **are working**, but the HD44780/ST7066 controller stayed in its uninitialized power-on `1-line` (`N=0`) state because 4-bit commands on **Wing B (`WB4..WB10`)** were not latched. Common causes on Pi 4: **(1)** Pi 4 USB VBUS is `5.15V`, making CMOS ST7066 `V_IH(min) = 0.7 × VDD = 3.60V` slightly above Spartan-6 `3.3V` logic levels; **(2)** an unseated/oxidized pin on the **Wing B** header (`WB4..WB10` = `D7..D4, E, RW, RS`) or LCD 16-pin solder header. | 1. Press down firmly on the **Wing B** header and 16-pin LCD socket, then click **`LCD Ref: GND`** in the Web DAW (`CC 85` re-runs the slow-strobed 40 µs HD44780 4-bit resync live).<br>2. Check continuity on `WB8` (`E` / LCD pin 6), `WB10` (`RS` / LCD pin 4), `WB9` (`RW` / LCD pin 5), and `WB7..WB4` (`D4..D7` / LCD pins 11–14).<br>3. If `5.15V` VBUS exceeds the LCD's `V_IH` threshold, drop LCD `VDD` by `~0.6V` (`4.5V` -> `V_IH = 3.15V`) or power via a 5.00V hub. |
| **Pi 4 audio crackles or USB disconnects under load** | Undervoltage on Pi 4 USB VBUS (`> 1.2 A` total draw across SSD + audio interface + Papilio + MPK mini). | Check `vcgencmd get_throttled` (must be `0x0`). Move SSD or USB audio interface onto a powered USB 3.0 hub, or power Papilio via barrel jack (`EXT` jumper). |