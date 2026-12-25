# Papilio Pro LX9 + RetroCade MegaWing: Kid-Friendly Starter Playbook

A step-by-step guide for parents and kids to set up, program, and experiment with the **Papilio Pro (Xilinx Spartan-6 LX9)** and **RetroCade MegaWing** using Arduino-style C++ sketches first, before diving into raw FPGA hardware design.

---

## 1. Hardware Checklist

Before starting, gather the following physical items:

* **Papilio Pro LX9 Board** (`XC6SLX9` FPGA)
* **RetroCade MegaWing** (seated firmly onto the Papilio Pro headers)
* **Mini-USB Cable** (data-capable, not charge-only—connects to the Papilio Pro USB port)
* **1/4-inch (6.35 mm) to 3.5 mm Stereo Adapter** + powered speakers or headphones (plugs into Audio Jack 1 on the MegaWing)
* **Optional:** MicroSD card (formatted FAT32) for playing `.mod`, `.ym`, or `.sid` retro music files

> **Hardware Tip:** Make sure the RetroCade MegaWing pins align cleanly with all three 16-pin wing rows on the Papilio Pro before applying power.

---

## 2. Software Setup (Zero FPGA Compile Time)

Instead of installing heavy FPGA synthesis tools right away, use **Papilio DesignLab**. It bundles pre-compiled FPGA bitstreams (containing a ZPUino soft-processor plus virtual Commodore SID and Yamaha YM2149 sound chips) so you can upload C++ sketches in seconds.

### Step 1: Download & Install DesignLab
1. Download **DesignLab v1.0.8** from the official GadgetFactory GitHub releases page (`GadgetFactory/DesignLab`).
2. Extract the archive to a short folder path without spaces (e.g., `C:\DesignLab` on Windows or `~/DesignLab` on Linux).
3. Launch the `DesignLab` executable.

### Step 2: Configure Drivers & Board Target
* **Windows:** If the board is not recognized when plugged in, run the FTDI USB driver installer located inside the DesignLab `drivers/` folder.
* **Linux:** Add your user to the `dialout` group (`sudo usermod -aG dialout $USER`) and log out/back in so DesignLab can access `/dev/ttyUSB0` and `/dev/ttyUSB1`.
* **In DesignLab:**
  1. Go to **Tools → Board** and select **Papilio Pro LX9**.
  2. Go to **Tools → Serial Port** and select the second FTDI port (usually the higher-numbered COM port or `/dev/ttyUSB1`).

---

## 3. First Test: Running the RetroCade Demo

1. Open **File → Examples → RetroCade** (or **ZPUino** examples) inside DesignLab.
2. Select the **RetroCade Synth** or **RetroCade Hardware Test** sketch.
3. Click the **Load Circuit** icon (the microchip/circuit button) first—this flashes the pre-built LX9 FPGA bitstream containing the virtual sound chips and LCD/joystick controllers.
4. Click **Upload** (the right-arrow button) to compile and send the C++ sketch to the soft-processor.
5. Verify:
   * Text appears on the 2x16 character LCD (adjust the blue contrast potentiometer on the MegaWing with a small screwdriver if the screen looks blank or solid blocks).
   * Moving the 5-way mini-joystick navigates menus or triggers sounds.
   * Audio plays through Audio Jack 1.

---

## 4. Hardware Quick-Reference (Arduino Pin Mapping)

When writing sketches inside DesignLab's ZPUino environment, the RetroCade MegaWing peripherals map to these Arduino-compatible pin numbers:

| Component | Signal / Function | Arduino Pin | Papilio Pro Pin |
| :--- | :--- | :---: | :---: |
| **5-Way Joystick** | Right | `27` | `P59` |
| **5-Way Joystick** | Left | `28` | `P57` |
| **5-Way Joystick** | Down | `29` | `P55` |
| **5-Way Joystick** | Up | `30` | `P50` |
| **5-Way Joystick** | Select (Push) | `31` | `P47` |
| **16x2 LCD** | Data Bit 7 (`DB7`) | `20` | `P84` |
| **16x2 LCD** | Data Bit 6 (`DB6`) | `21` | `P82` |
| **16x2 LCD** | Data Bit 5 (`DB5`) | `22` | `P80` |
| **16x2 LCD** | Data Bit 4 (`DB4`) | `23` | `P78` |
| **16x2 LCD** | Enable (`E`) | `24` | `P74` |
| **16x2 LCD** | Read/Write (`R/W`) | `25` | `P95` |
| **16x2 LCD** | Register Select (`RS`) | `26` | `P62` |
| **16x2 LCD** | Contrast | `46` | `P133` |
| **Audio Jacks** | Jack 1 Right / Left | `16` / `17` | `P99` / `P97` |
| **Audio Jacks** | Jack 2 Left / Right | `18` / `19` | `P92` / `P87` |
| **MIDI** | MIDI Out (`TX`) / In (`RX`) | `32` / `33` | `P114` / `P115` |
| **MicroSD** | `DO` / `SCK` / `DI` / `CS` | `42` / `43` / `44` / `45` | `P126` / `P127` / `P131` / `P132` |

---

## 5. Kid-Friendly Teaching Progression

Keep sessions short (20–30 minutes) and focused on immediate visual or musical feedback.

### Stage 1: "Hello World" on the LCD (Variables & Loops)
* **Goal:** Print your kid's name on line 1 and a live seconds counter on line 2.
* **Concepts learned:** `setup()`, `loop()`, `lcd.setCursor()`, `lcd.print()`, `delay()`.
* **Mini-Challenge:** Make their name scroll across the screen or blink when `Select` is pressed.

### Stage 2: Joystick Soundboard (Conditionals & Inputs)
* **Goal:** Read the 5-way joystick (`digitalRead` on pins 27–31) and trigger a different musical note or sound effect for Up, Down, Left, Right, and Center.
* **Concepts learned:** `if / else` statements, `INPUT_PULLUP`, active-low button logic (pressed = `LOW`).
* **Mini-Challenge:** Display the name of the note or direction on the LCD every time the joystick moves.

### Stage 3: Retro Chiptune Sequencer (Arrays & Loops)
* **Goal:** Store a melody (like a video game theme) in an array of frequencies and durations, and step through it with a `for` loop.
* **Concepts learned:** Arrays, `for` loops, functions, pitch vs. duration.
* **Mini-Challenge:** Use Joystick Up/Down to speed up or slow down the tempo live while the song plays.

### Stage 4: Peek Under the Hood (What Makes an FPGA Special)
* **Goal:** Explain that unlike a normal microcontroller, the Papilio Pro doesn't actually have a physical SID sound chip or CPU—it **built them out of programmable logic gates** inside the Spartan-6 LX9.
* **Next Step (Optional):** Install **Xilinx ISE WebPACK 14.7** so you can open DesignLab's schematic editor and show how virtual wires connect the ZPUino CPU core to the YM2149 and SID blocks.

---

## 6. Troubleshooting Quick Fixes

* **LCD shows blank screen or solid white/black boxes:** Turn the small contrast trimpot on the RetroCade MegaWing gently with a small Phillips screwdriver until text appears clearly.
* **Upload fails with timeout / no response:** Make sure you clicked **Load Circuit** first so the soft-processor is loaded into the FPGA, and double-check that you selected the second FTDI serial port in **Tools → Serial Port**.
* **No sound from headphones:** Confirm headphones are plugged into **Audio Jack 1** (not Jack 2, unless routed in code) and check that the adapter is fully seated.
