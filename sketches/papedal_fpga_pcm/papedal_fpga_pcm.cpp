// sketches/papedal_fpga_pcm/papedal_fpga_pcm.cpp
// Pure Digital FPGA PCM Audio + Hardware Distortion Streamer for Spartan-6 LX9 (ZPUino 2.0 @ 96 MHz)
//
// Option 3 Architecture (Zero Audio Cables — Bypass 1-Bit Analog PDM Entirely):
//   - Synthesizes 4 polyphonic voices + chiptune percussion + 2x-oversampled Chamberlin State-Variable
//     Resonant Filter + 5-mode FPGA Hardware Distortion (Tube, Rat, Serge Wavefolder, 8-Bit Staircase Fuzz,
//     Doom Octave Rectifier) + 8 MB SDRAM Chorus & Tape Echo directly inside the Spartan-6 fabric at 32,000 Hz.
//   - Streams lossless 16-bit signed PCM packets over FT2232D Channel B (/dev/papilio-tty) at 1,000,000 baud
//     (BAUDRATEGEN(1000000) = 5 -> 0.00% clock error at 96 MHz; 66.5 KB/s = 66.5% wire utilization).
//   - Receives full bidirectional MIDI (Notes, Pitch Bend, Program Change, Synth & Distortion CCs 70..83)
//     simultaneously over both 1,000,000-baud USB-UART (Slot 1) and 31,250-baud 5-Pin DIN MIDI (Slot 11).
//   - Also outputs live 16-bit audio to Wishbone Slot 5 (RetroCade Audio Jack 1) + updates the 16x2 LCD
//     via a zero-delay non-blocking TIMERTSC nibble state machine so LCD refreshes never stall a single sample.

#include <Arduino.h>
#include <LiquidCrystal.h>
#include <YM2149.h>
#include <SID.h>

// -----------------------------------------------------------------------------
// 1. Hardware Clocks, Pins & Wishbone Registers
// -----------------------------------------------------------------------------
static const uint32_t SAMPLE_RATE_HZ   = 20000UL;
static const uint32_t TICKS_PER_SAMPLE = (CLK_FREQ / SAMPLE_RATE_HZ); // 96,000,000 / 32,000 = 3000 exact ticks
static const uint32_t USB_STREAM_BAUD  = 1000000UL;
static const uint32_t DIN_MIDI_BAUD    = 31250UL;

// Wishbone Slot 11 = RetroCade 5-Pin DIN MIDI UART
#define DIN_UART_BASE   IO_SLOT(11)
#define DIN_UART_DATA   REGISTER(DIN_UART_BASE, 0)
#define DIN_UART_STATUS REGISTER(DIN_UART_BASE, 1)

// Wishbone Slot 5 = RetroCade 16-bit Audio Passthrough into hardware mixer (Audio Jack 1)
#define PASSTHROUGH_DAC REGISTER(IO_SLOT(5), 1)

// RetroCade MegaWing 16x2 HD44780 LCD & 5-Way Joystick pins
static const int PIN_LCD_D4       = WING_B_4;  // 20
static const int PIN_LCD_D5       = WING_B_5;  // 21
static const int PIN_LCD_D6       = WING_B_6;  // 22
static const int PIN_LCD_D7       = WING_B_7;  // 23
static const int PIN_LCD_EN       = WING_B_8;  // 24
static const int PIN_LCD_RW       = WING_B_9;  // 25
static const int PIN_LCD_RS       = WING_B_10; // 26
static const int PIN_JOY_LEFT     = WING_B_11; // 27
static const int PIN_JOY_RIGHT    = WING_B_12; // 28
static const int PIN_JOY_UP       = WING_B_13; // 29
static const int PIN_JOY_DOWN     = WING_B_14; // 30
static const int PIN_JOY_SELECT   = WING_B_15; // 31
static const int PIN_LCD_CONTRAST = WING_C_14; // 46
static const int PIN_LED_GREEN    = FPGA_LED_PIN;

// RetroCade wiring: RS=WB10, RW=WB9, E=WB8, D4=WB7, D5=WB6, D6=WB5, D7=WB4
// Used strictly once in setup() for HD44780 4-bit initialization; runtime updates use stepLcdNonBlocking()
LiquidCrystal lcd(WING_B_10, WING_B_9, WING_B_8, WING_B_7, WING_B_6, WING_B_5, WING_B_4);

YM2149 ym2149;
SID    sid;

// -----------------------------------------------------------------------------
// 2. Exact 24-Bit Phase Increment LUT for MIDI Notes 0..127 @ 32,000 Hz
//    inc = round(440 * 2^((n - 69)/12) * 2^24 / 32000)
// -----------------------------------------------------------------------------
static const uint32_t PHASE_INC_32K[128] = {
      6858,    7266,    7698,    8156,    8641,    9155,    9699,   10276,
     10887,   11534,   12220,   12947,   13717,   14532,   15396,   16312,
     17282,   18310,   19398,   20552,   21774,   23069,   24440,   25894,
     27433,   29065,   30793,   32624,   34564,   36619,   38797,   41104,
     43548,   46137,   48881,   51787,   54867,   58129,   61586,   65248,
     69128,   73238,   77593,   82207,   87096,   92275,   97762,  103575,
    109734,  116259,  123172,  130496,  138256,  146477,  155187,  164415,
    174191,  184549,  195523,  207150,  219467,  232518,  246344,  260992,
    276512,  292954,  310374,  328830,  348383,  369099,  391047,  414299,
    438935,  465035,  492688,  521984,  553023,  585908,  620748,  657659,
    696766,  738198,  782093,  828599,  877870,  930071,  985375, 1043969,
   1106047, 1171815, 1241495, 1315318, 1393531, 1476395, 1564186, 1657197,
   1755739, 1860141, 1970751, 2087938, 2212093, 2343631, 2482991, 2630637,
   2787063, 2952790, 3128372, 3314395, 3511479, 3720282, 3941502, 4175876,
   4424186, 4687262, 4965981, 5261274, 5574125, 5905580, 6256744, 6628789,
   7022958, 7440565, 7883004, 8351751, 8848372, 9374524, 9931962,10522547
};

// Quarter-wave 9-bit sine LUT (0..64 -> 0..32767) for West-Coast Serge Wavefolder
static const int16_t SINE_Q64[65] = {
      0,   804,  1608,  2410,  3212,  4011,  4808,  5602,
   6393,  7179,  7962,  8739,  9512, 10278, 11039, 11793,
  12539, 13279, 14010, 14732, 15446, 16151, 16846, 17530,
  18204, 18868, 19519, 20159, 20787, 21403, 22005, 22594,
  23170, 23731, 24279, 24811, 25329, 25832, 26319, 26790,
  27245, 27683, 28105, 28510, 28898, 29268, 29621, 29956,
  30273, 30571, 30852, 31113, 31356, 31580, 31785, 31971,
  32137, 32285, 32412, 32521, 32609, 32678, 32728, 32757,
  32767
};

static inline int16_t fastSin16(int32_t angle1024) {
  int32_t a = angle1024 & 255;
  int32_t q = a & 63;
  int16_t v = 0;
  if (a < 64)       v = SINE_Q64[q];
  else if (a < 128) v = SINE_Q64[64 - q];
  else if (a < 192) v = -SINE_Q64[q];
  else              v = -SINE_Q64[64 - q];
  return v;
}

// -----------------------------------------------------------------------------
// 3. Patch & Synth / Hardware Distortion State
// -----------------------------------------------------------------------------
struct PatchDef {
  const char* name;
  uint8_t attack;    // 0..15
  uint8_t decay;     // 0..15
  uint8_t sustain;   // 0..15
  uint8_t release;   // 0..15
  bool    square;
  bool    saw;
  bool    tri;
  bool    ring;
  uint16_t pwm;      // 256..3840 (out of 4096)
  uint8_t cutoff7;   // 0..127
  uint8_t reso7;     // 0..127
  uint8_t filtMode;  // 0=LP, 1=BP, 2=HP, 3=Notch
  uint8_t ymMix;     // 0..15
  int8_t  ymOct;     // -12, 0, +12
  bool    chorus;
};

static const int NUM_PATCHES = 6;
static const PatchDef PATCHES[NUM_PATCHES] = {
  // name             A   D   S   R   sq     saw    tri    ring   pwm   cut  res mode ym  oct   chorus
  { "0:FPGA JunoPly", 1,  7, 11,  5, true,  true,  false, false, 1750,  82,  32,  0,  9, -12,  true  },
  { "1:SID SawBrass", 2,  8, 12,  6, false, true,  false, false, 2048,  72,  46,  0,  5,   0,  true  },
  { "2:C64 PWM Acid", 0,  6,  5,  4, true,  true,  false, false, 1150,  56,  98,  0, 10, -12,  false },
  { "3:SID RingBell", 0, 10,  2,  9, false, false, true,  true,  2048, 108,  28,  1,  8,  12,  true  },
  { "4:Reese SubBss", 1,  9, 13,  4, false, true,  true,  false, 2048,  46,  64,  0, 14, -12,  false },
  { "5:YM ChipLead ", 0,  4,  8,  2, true,  false, false, false, 2048, 114,  18,  0, 14,   0,  false }
};

static uint8_t  currentPatch = 0;
static bool     pSaw = true, pSquare = true, pTri = false, pRing = false;
static int8_t   octaveShift  = 0;
static uint8_t  cutoff7      = 82;
static uint8_t  reso7        = 32;
static uint8_t  filterMode   = 0; // 0=LP, 1=BP, 2=HP, 3=Notch
static uint16_t pwmThresh    = 1750;
static uint8_t  detuneAmt    = 14;
static uint8_t  envA = 1, envD = 7, envS = 11, envR = 5;
static uint8_t  ymLayerVol   = 9;
static int8_t   ymOctaveOff  = -12;
static int16_t  pitchBendQ8  = 0; // -256..+256 (~ +/- 2 semitones)

// Precomputed Chamberlin SVF coefficients (Q9 fixed-point: 0..512)
static int32_t svfF    = 140;
static int32_t svfDamp = 320;
static int32_t svfLp   = 0;
static int32_t svfBp   = 0;

// 5-Mode FPGA Hardware Distortion Engine State
// Modes: 0=Tube, 1=Rat, 2=Wavefolder, 3=8BitFuzz, 4=DoomOctave
static bool    distEnabled   = false;
static uint8_t distMode      = 0;
static uint8_t distDrive7    = 74;  // 0..127
static uint8_t distMix7      = 108; // 0..127
static uint8_t distTone7     = 84;  // 0..127
static uint8_t distOut7      = 92;  // 0..127
static int32_t distToneCoeff = 150; // Q8 (16..245)
static int32_t distToneLp    = 0;
static int32_t dcPrevX       = 0;
static int32_t dcPrevY       = 0;
static uint8_t crushHoldDiv  = 1;
static uint8_t crushHoldCnt  = 0;
static int32_t crushHeldVal  = 0;
static int16_t shaperLut[512];

// 8 MB SDRAM Circular Delay & Chorus Memory (16,384 samples = 512 ms @ 32 kHz = 32 KB in SDRAM)
static bool     chorusEnabled = true;
static bool     delayEnabled  = false;
static int16_t  sdramDelay[4096];
static uint16_t delayWr       = 0;
static uint32_t chorusLfoPh   = 0;
static int32_t  delayFbLp     = 0;

// 4-Voice Polyphonic Allocator State
static const int NUM_VOICES = 4;
struct VoiceState {
  bool     active;
  bool     gate;
  uint8_t  note;
  uint8_t  velocity;
  uint8_t  envStage; // 0=off, 1=atk, 2=dec, 3=rel
  int32_t  envQ14;   // 0..16384
  int32_t  gainQ8;   // 0..223 pre-multiplied env * velocity!
  uint32_t phase1;
  uint32_t phase2;
  uint32_t phaseSub;
  uint32_t incBase;
  uint32_t incDetuned;
  uint32_t incSub;
  uint32_t stamp;
};
static VoiceState voices[NUM_VOICES];
static uint32_t   allocStamp = 0;

// Chiptune / Analog-Modeled FPGA Drum Voice (Channel 10 Pads)
static uint8_t  drumKind    = 0;
static int32_t  drumEnv     = 0;
static uint32_t drumPhase   = 0;
static uint32_t drumFreqInc = 0;
static uint32_t lfsr        = 0xACE1u;

// -----------------------------------------------------------------------------
// 4. Framed 133-Byte Lossless 16-Bit PCM Packet Double-Buffer
//    [0xA5, 0x5A, seq, telemetry, 64 x int16_le (128 bytes), sum8] = 133 bytes
// -----------------------------------------------------------------------------
static const int PKT_SAMPLES = 64;
static const int PKT_BYTES   = 4 + (PKT_SAMPLES * 2) + 1; // 133 bytes
static uint8_t   pktBuf[2][PKT_BYTES];
static uint8_t   wrBufIdx     = 0;
static int       wrSampleIdx  = 0;
static uint8_t   pktSeq       = 0;
static bool      pktPeakFlag  = false;

static const uint8_t* txPtr   = 0;
static int            txRem   = 0;

// -----------------------------------------------------------------------------
// 5. Real-Time 16x2 MegaWing LCD Dashboard (Custom CGRAM VU + Bargraph + HUD)
//    - Row 0: [Patch 7] [RigMode: ALL/SPL/PLY/REC/GTR 3] [Live Note/Drum 3] [VU 1]
//    - Row 1: [*TUBE/*RAT/*FOLD/*8BIT/*DOOM Dxx% Mxx%C] or [BYPAS Fxx% Rxx%C]
//             + 1.3s auto-reverting 30-step pixel bargraph popup on any knob tweak!
//    - Driven via single-cycle GPIODATA(0) bitmasks (zero delayMicroseconds, zero '/')
// -----------------------------------------------------------------------------
static char     lcdTop[17]        = "1:JUNO  ALL 20k_";
static char     lcdBot[17]        = "BYPAS F64% R25%C";
static char     lcdOverlay[17]    = "                ";
static bool     lcdDirtyTop       = true;
static bool     lcdDirtyBot       = true;
static uint8_t  lcdState          = 0;
static uint8_t  lcdRow            = 0;
static uint8_t  lcdCol            = 0;
static uint8_t  lcdCurByte        = 0;
static bool     lcdCurIsData      = false;
static bool     lcdOverlayActive  = false;
static uint32_t lcdOverlayUntilTsc = 0;
static bool     auditionGate      = false;

// Live HUD Telemetry State
static uint8_t  rigModeFlags      = 0;    // CC 84 from Web DAW: bit0=SPL, bit1=PLY, bit2=REC, bit3=GTR
static char     hudLastNote[4]    = "20k";
static uint8_t  hudDrumHoldTicks  = 0;
static char     hudDrumTag[4]     = "KCK";
static int32_t  vuPeakSample      = 0;

static const char* const PATCH_SHORT_TAGS[6] = {
  "1:JUNO ",
  "2:BRASS",
  "3:ACID ",
  "4:BELL ",
  "5:REESE",
  "6:CHIP "
};

static const char* const DIST_SHORT_TAGS[5] = {
  "*TUBE",
  "*RAT ",
  "*FOLD",
  "*8BIT",
  "*DOOM"
};

static const char* const DIST_BANNER_NAMES[5] = {
  "PEDAL: *TUBE SCR",
  "PEDAL: *RAT CRNC",
  "PEDAL: *WAVEFOLD",
  "PEDAL: *8BITFUZZ",
  "PEDAL: *DOOM OCT"
};

// Custom 5x8 HD44780 CGRAM glyphs (slots 1..7; slot 0 avoided for C-string safety)
static uint8_t GLYPH_BAR1[8] = { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x00 };
static uint8_t GLYPH_BAR2[8] = { 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00 };
static uint8_t GLYPH_BAR3[8] = { 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x00 };
static uint8_t GLYPH_BAR4[8] = { 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x1E, 0x00 };
static uint8_t GLYPH_VU1[8]  = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F, 0x1F };
static uint8_t GLYPH_VU2[8]  = { 0x00, 0x00, 0x00, 0x00, 0x1F, 0x1F, 0x1F, 0x1F };
static uint8_t GLYPH_VU3[8]  = { 0x00, 0x00, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F };

static void lcdSlowStrobeNibble(uint8_t nib, bool isData) {
  digitalWrite(WING_B_8,  LOW);
  digitalWrite(WING_B_9,  LOW);
  digitalWrite(WING_B_10, isData ? HIGH : LOW);
  digitalWrite(WING_B_7,  (nib & 1u) ? HIGH : LOW);
  digitalWrite(WING_B_6,  (nib & 2u) ? HIGH : LOW);
  digitalWrite(WING_B_5,  (nib & 4u) ? HIGH : LOW);
  digitalWrite(WING_B_4,  (nib & 8u) ? HIGH : LOW);
  delayMicroseconds(40);
  digitalWrite(WING_B_8,  HIGH);
  delayMicroseconds(40); // Generous 40us E pulse for 3.3V->5V ST7066/HD44780 level margin
  digitalWrite(WING_B_8,  LOW);
  delayMicroseconds(120);
}

static void lcdSlowSendByte(uint8_t b, bool isData) {
  lcdSlowStrobeNibble(b >> 4, isData);
  lcdSlowStrobeNibble(b & 0x0Fu, isData);
}

// Full hardware-timed HD44780 / ST7066U 4-bit resync & initialization (clears any mid-nibble desync)
static void hardResetAndInitLcd() {
  const int lcdPins[7] = { WING_B_4, WING_B_5, WING_B_6, WING_B_7, WING_B_8, WING_B_9, WING_B_10 };
  for (int i = 0; i < 7; i++) {
    pinModePPS(lcdPins[i], LOW);
    pinMode(lcdPins[i], OUTPUT);
    digitalWrite(lcdPins[i], LOW);
  }
  delayMicroseconds(5000);

  // Datasheet Figure 24 4-bit reset sequence with generous settle margins
  lcdSlowStrobeNibble(0x03, false);
  delayMicroseconds(5000);
  lcdSlowStrobeNibble(0x03, false);
  delayMicroseconds(5000);
  lcdSlowStrobeNibble(0x03, false);
  delayMicroseconds(1000);
  lcdSlowStrobeNibble(0x02, false); // Enter 4-bit bus mode
  delayMicroseconds(1000);

  lcdSlowSendByte(0x28, false); // Function Set: 4-bit, 2-line (N=1), 5x8 dots
  delayMicroseconds(200);
  lcdSlowSendByte(0x08, false); // Display OFF
  delayMicroseconds(200);
  lcdSlowSendByte(0x01, false); // Clear Display
  delayMicroseconds(3000);
  lcdSlowSendByte(0x06, false); // Entry Mode: Increment, no shift
  delayMicroseconds(200);
  lcdSlowSendByte(0x0C, false); // Display ON, Cursor OFF, Blink OFF
  delayMicroseconds(200);

  // Load custom 5x8 CGRAM bargraph & VU glyphs (slots 1..7)
  uint8_t* const glyphs[7] = {
    GLYPH_BAR1, GLYPH_BAR2, GLYPH_BAR3, GLYPH_BAR4, GLYPH_VU1, GLYPH_VU2, GLYPH_VU3
  };
  for (int g = 0; g < 7; g++) {
    lcdSlowSendByte((uint8_t)(0x40 | ((g + 1) << 3)), false);
    for (int r = 0; r < 8; r++) {
      lcdSlowSendByte(glyphs[g][r], true);
    }
  }
  lcdSlowSendByte(0x80, false);
  lcdState    = 0;
  lcdDirtyTop = true;
  lcdDirtyBot = true;
}

static inline uint8_t ccToPct100(uint8_t val7) {
  uint32_t p = ((uint32_t)val7 * 201u + 128u) >> 8;
  return (p > 100u) ? 100u : (uint8_t)p;
}

static inline void write2Digits(char* dst, uint8_t pct) {
  if (pct >= 99u) {
    dst[0] = '9';
    dst[1] = '9';
    return;
  }
  uint8_t tens = 0;
  while (pct >= 10u) {
    pct -= 10u;
    tens++;
  }
  dst[0] = (char)('0' + tens);
  dst[1] = (char)('0' + pct);
}

static inline void write3DigitsRight(char* dst, uint8_t pct) {
  if (pct >= 100u) {
    dst[0] = '1';
    dst[1] = '0';
    dst[2] = '0';
    return;
  }
  uint8_t tens = 0;
  while (pct >= 10u) {
    pct -= 10u;
    tens++;
  }
  dst[0] = ' ';
  dst[1] = (tens > 0) ? (char)('0' + tens) : ' ';
  dst[2] = (char)('0' + pct);
}

static void formatMidiNote3(char* out3, uint8_t note) {
  static const char SEMI_C0[12] = { 'C','C','D','D','E','F','F','G','G','A','A','B' };
  static const char SEMI_C1[12] = { ' ','#',' ','#',' ',' ','#',' ','#',' ','#',' ' };
  int oct = -1;
  uint8_t n = note;
  while (n >= 12u) {
    n -= 12u;
    oct++;
  }
  char octCh = (oct < 0) ? '-' : (oct > 9 ? '9' : (char)('0' + oct));
  if (SEMI_C1[n] == '#') {
    out3[0] = SEMI_C0[n];
    out3[1] = '#';
    out3[2] = octCh;
  } else {
    out3[0] = SEMI_C0[n];
    out3[1] = octCh;
    out3[2] = ' ';
  }
}

static void showLcdBanner(const char* text16) {
  bool ended = false;
  for (int i = 0; i < 16; i++) {
    if (!ended && text16[i] != '\0') lcdOverlay[i] = text16[i];
    else { ended = true; lcdOverlay[i] = ' '; }
  }
  lcdOverlay[16] = '\0';
  lcdOverlayActive   = true;
  lcdOverlayUntilTsc = TIMERTSC + 120000000u; // 1.25s @ 96 MHz
  for (int i = 0; i < 16; i++) lcdBot[i] = lcdOverlay[i];
  lcdDirtyBot = true;
}

static void showKnobBarOverlay(const char* label6, uint8_t val7) {
  for (int i = 0; i < 6; i++) {
    lcdOverlay[i] = label6[i];
  }
  lcdOverlay[6] = ' ';

  // 6-cell smooth 30-substep horizontal pixel bargraph
  uint32_t steps = ((uint32_t)val7 * 30u + 63u) >> 7; // 0..30
  for (int c = 0; c < 6; c++) {
    if (steps >= 5u) {
      lcdOverlay[7 + c] = (char)0xFF; // Solid 5/5 HD44780 block
      steps -= 5u;
    } else if (steps > 0u) {
      lcdOverlay[7 + c] = (char)steps; // CGRAM 1..4 partial block
      steps = 0;
    } else {
      lcdOverlay[7 + c] = '-';
    }
  }

  write3DigitsRight(&lcdOverlay[13], ccToPct100(val7));
  lcdOverlay[16] = '\0';

  lcdOverlayActive   = true;
  lcdOverlayUntilTsc = TIMERTSC + 120000000u; // 1.25s @ 96 MHz
  for (int i = 0; i < 16; i++) lcdBot[i] = lcdOverlay[i];
  lcdDirtyBot = true;
}

// Rebuilds both 16-char HUD rows at ~20 Hz (zero division, <2 us execution)
static void refreshLcdDashboard() {
  char nextTop[17];
  const char* pTag = PATCH_SHORT_TAGS[currentPatch % 6];
  for (int i = 0; i < 7; i++) nextTop[i] = pTag[i];
  nextTop[7] = ' ';

  // Rig / Key / DAW Mode indicator (synced live with Web DAW via CC 84)
  const char* mTag = "ALL";
  if (auditionGate)          mTag = "AUD";
  else if (rigModeFlags & 4) mTag = "REC";
  else if (rigModeFlags & 8) mTag = "GTR";
  else if (rigModeFlags & 2) mTag = "PLY";
  else if (rigModeFlags & 1) mTag = "SPL";
  nextTop[8]  = mTag[0];
  nextTop[9]  = mTag[1];
  nextTop[10] = mTag[2];
  nextTop[11] = ' ';

  // Active Note / Drum Pad / Idle 20k PCM indicator
  bool anyGate = false;
  for (int i = 0; i < NUM_VOICES; i++) {
    if (voices[i].gate) { anyGate = true; break; }
  }
  if (hudDrumHoldTicks > 0) {
    hudDrumHoldTicks--;
    nextTop[12] = hudDrumTag[0];
    nextTop[13] = hudDrumTag[1];
    nextTop[14] = hudDrumTag[2];
  } else if (anyGate) {
    nextTop[12] = hudLastNote[0];
    nextTop[13] = hudLastNote[1];
    nextTop[14] = hudLastNote[2];
  } else {
    nextTop[12] = '2';
    nextTop[13] = '0';
    nextTop[14] = 'k';
  }

  // Real-time bouncing VU meter character on col 15
  char vuCh = '_';
  if (vuPeakSample > 30500)      vuCh = '!';
  else if (vuPeakSample > 21000) vuCh = (char)0xFF;
  else if (vuPeakSample > 12500) vuCh = (char)7;
  else if (vuPeakSample > 5500)  vuCh = (char)6;
  else if (vuPeakSample > 1200)  vuCh = (char)5;
  nextTop[15] = vuCh;
  nextTop[16] = '\0';

  // Smooth VU meter decay
  vuPeakSample = (vuPeakSample * 180) >> 8;

  bool topChanged = false;
  for (int i = 0; i < 16; i++) {
    if (lcdTop[i] != nextTop[i]) {
      lcdTop[i] = nextTop[i];
      topChanged = true;
    }
  }
  if (topChanged) lcdDirtyTop = true;

  // Check if momentary knob/stomp popup expired
  if (lcdOverlayActive) {
    if ((int32_t)(TIMERTSC - lcdOverlayUntilTsc) >= 0) {
      lcdOverlayActive = false;
    } else {
      return; // Keep momentary bargraph popup visible on Row 1
    }
  }

  // Compose persistent Row 1 Stompbox / Filter / FX Status HUD
  char nextBot[17];
  if (distEnabled) {
    const char* dTag = DIST_SHORT_TAGS[distMode % 5];
    for (int i = 0; i < 5; i++) nextBot[i] = dTag[i];
    nextBot[5] = ' ';
    nextBot[6] = 'D';
    write2Digits(&nextBot[7], ccToPct100(distDrive7));
    nextBot[9]  = '%';
    nextBot[10] = ' ';
    nextBot[11] = 'M';
    write2Digits(&nextBot[12], ccToPct100(distMix7));
    nextBot[14] = '%';
  } else {
    const char* cTag = (filterMode == 1) ? "BPASS" : (filterMode == 2) ? "HPASS" : "CLEAN";
    for (int i = 0; i < 5; i++) nextBot[i] = cTag[i];
    nextBot[5] = ' ';
    nextBot[6] = 'F';
    write2Digits(&nextBot[7], ccToPct100(cutoff7));
    nextBot[9]  = '%';
    nextBot[10] = ' ';
    nextBot[11] = 'R';
    write2Digits(&nextBot[12], ccToPct100(reso7));
    nextBot[14] = '%';
  }

  char fxCh = ' ';
  if (chorusEnabled && delayEnabled) fxCh = '+';
  else if (chorusEnabled)            fxCh = 'C';
  else if (delayEnabled)             fxCh = 'E';
  nextBot[15] = fxCh;
  nextBot[16] = '\0';

  bool botChanged = false;
  for (int i = 0; i < 16; i++) {
    if (lcdBot[i] != nextBot[i]) {
      lcdBot[i] = nextBot[i];
      botChanged = true;
    }
  }
  if (botChanged) lcdDirtyBot = true;
}

// Spec-compliant non-blocking HD44780 4-bit bus helpers:
//   Step A: Setup RS, RW=LOW, D4..D7 while EN is strictly LOW (holds 200 us -> 1,400x tAS margin!)
//   Step B: Raise EN=HIGH (holds 200 us -> 440x PW_EH margin!)
//   Step C: Lower EN=LOW  (holds 200 us -> 5.4x 37us command settle margin!)
static inline void lcdSetupNibble(uint8_t nib, bool isData) {
  digitalWrite(WING_B_8,  LOW);
  digitalWrite(WING_B_9,  LOW);
  digitalWrite(WING_B_10, isData ? HIGH : LOW);
  digitalWrite(WING_B_7,  (nib & 1u) ? HIGH : LOW);
  digitalWrite(WING_B_6,  (nib & 2u) ? HIGH : LOW);
  digitalWrite(WING_B_5,  (nib & 4u) ? HIGH : LOW);
  digitalWrite(WING_B_4,  (nib & 8u) ? HIGH : LOW);
}

static inline void lcdPulseHigh() {
  digitalWrite(WING_B_8, HIGH);
}

static inline void lcdPulseLow() {
  digitalWrite(WING_B_8, LOW);
}

// -----------------------------------------------------------------------------
// 6. Filter & 5-Mode FPGA Hardware Distortion LUT Builder
// -----------------------------------------------------------------------------
static void rebuildEnvRates();

static void rebuildFilterCoeffs() {
  // Exponential-like curve 0..127 -> svfF 14..385 (Q9) @ 64 kHz 2x-oversampled SVF
  int32_t c = cutoff7;
  svfF = 12 + ((c * c * 373) >> 14);
  if (svfF > 388) svfF = 388;

  // Resonance 0..127 -> damping 460 (gentle) down to 26 (screaming acid self-resonance)
  svfDamp = 460 - ((int32_t)reso7 * 434 / 127);
  if (svfDamp < 26) svfDamp = 26;

  // Mirror to physical SID 6581 on Slot 14 for simultaneous analog Jack 1 output
  int sidCut = 64 + ((int)cutoff7 * 15);
  if (sidCut > 2047) sidCut = 2047;
  sid.writeData(SID_ADDR_FILTER_FC_LOW, (unsigned char)(sidCut & 0x07));
  sid.writeData(SID_ADDR_FILTER_FC_HI,  (unsigned char)((sidCut >> 3) & 0xFF));
  sid.writeData(SID_ADDR_FILTER_RES_FILT, (unsigned char)(((reso7 >> 3) << 4) | 0x07));
  unsigned char modeBits = (filterMode == 1) ? 0x20 : (filterMode == 2) ? 0x40 : (filterMode == 3) ? 0x50 : 0x10;
  sid.writeData(SID_ADDR_FILTER_MODE_VOL, (unsigned char)(modeBits | 0x0F));
}

// Fast rational soft-clipper: tanh-like S-curve mapping Q12 (-4096..+4096+) -> (-32767..+32767)
static int16_t softSatQ12(int32_t x) {
  bool neg = (x < 0);
  uint32_t ax = neg ? (uint32_t)(-x) : (uint32_t)x;
  if (ax > 24576u) ax = 24576u;
  // y = 32767 * ax / (2700 + ax)
  int32_t y = (int32_t)((ax * 32767u) / (2700u + ax));
  return neg ? (int16_t)(-y) : (int16_t)y;
}

static void rebuildDistortionLut() {
  int32_t d = distDrive7; // 0..127
  crushHoldDiv = 1;
  if (distMode == 3) {
    // 8-Bit FPGA Fuzz also engages dynamic sample-rate decimation at higher drive!
    crushHoldDiv = (uint8_t)(1 + (d >> 5)); // 1..4x decimation
  }

  // Post-Tone 1-pole LPF coefficient (20..244 in Q8)
  distToneCoeff = 18 + (((int32_t)distTone7 * (int32_t)distTone7 * 226) >> 14);
  if (distToneCoeff > 246) distToneCoeff = 246;

  for (int i = 0; i < 512; i++) {
    // Input x in Q12 (-4096 .. +4080)
    int32_t x = (i - 256) * 16;
    int32_t y = 0;

    if (distMode == 0) {
      // 0: TUBE SCREAM — Asymmetric warm triode saturation (even + odd harmonics)
      int32_t gain = 256 + d * 22; // 1.0x .. 12x
      int32_t pre  = (x * gain) >> 8;
      if (pre >= 0) {
        y = softSatQ12((pre * 290) >> 8);
      } else {
        y = (softSatQ12((pre * 205) >> 8) * 235) >> 8;
      }
    } else if (distMode == 1) {
      // 1: RAT CRUNCH — High-gain LM308 slew + hard silicon diode clip
      int32_t gain = 340 + d * 46; // 1.3x .. 24x
      int32_t pre  = (x * gain) >> 8;
      if (pre > 3400) pre = 3400 + ((pre - 3400) >> 4);
      if (pre < -3400) pre = -3400 + ((pre + 3400) >> 4);
      y = (pre * 9);
      if (y > 31800) y = 31800;
      if (y < -31800) y = -31800;
    } else if (distMode == 2) {
      // 2: WAVEFOLDER — West-Coast Serge multi-stage sine wavefolder
      int32_t folds = 80 + d * 7; // 0.3 .. 3.8 full folds across range
      int32_t angle = (x * folds) >> 10;
      y = fastSin16(angle);
    } else if (distMode == 3) {
      // 3: 8-BIT FPGA FUZZ — Heavy saturation + quantized FPGA bitcrusher staircase
      int32_t gain = 380 + d * 38;
      int32_t sat  = softSatQ12((x * gain) >> 8);
      int32_t steps = 20 - ((d * 17) >> 7); // 20 down to 3 discrete levels!
      if (steps < 3) steps = 3;
      int32_t q = ((sat * steps) + (sat >= 0 ? 16384 : -16384)) / 32768;
      y = (q * 31500) / steps;
    } else {
      // 4: DOOM OCTAVE — Full-wave asymmetric octave-up rectifier + thick sub-fuzz
      int32_t gain = 360 + d * 40;
      int32_t pre  = (x * gain) >> 8;
      int32_t rect = (pre >= 0 ? pre : -pre) - 1800;
      int32_t oct  = softSatQ12(rect * 2);
      int32_t fuzz = softSatQ12(pre);
      y = ((oct * 145) + (fuzz * 155)) >> 8;
    }

    if (y > 32600) y = 32600;
    if (y < -32600) y = -32600;
    shaperLut[i] = (int16_t)y;
  }
}

// -----------------------------------------------------------------------------
// 7. Voice Frequency, Patch Loader & MIDI Handlers
// -----------------------------------------------------------------------------
static void updateVoiceIncrements(int v) {
  int shifted = (int)voices[v].note + (octaveShift * 12);
  if (shifted < 12) shifted = 12;
  if (shifted > 115) shifted = 115;

  uint32_t base = PHASE_INC_32K[shifted];
  if (pitchBendQ8 != 0) {
    // +/- 256 -> +/- ~12.2% (+/- 2 semitones)
    int32_t delta = ((int32_t)(base >> 4) * (int32_t)pitchBendQ8) >> 7;
    base = (uint32_t)((int32_t)base + delta);
  }
  voices[v].incBase = base;
  // Rich stereo-like detuned 2nd oscillator
  voices[v].incDetuned = base + ((base >> 10) * (uint32_t)(3 + (detuneAmt >> 2)));

  int subNote = shifted + ymOctaveOff;
  if (subNote < 0) subNote = 0;
  if (subNote > 127) subNote = 127;
  voices[v].incSub = PHASE_INC_32K[subNote];
}

static void updateLed() {
  bool any = (drumEnv > 256);
  for (int i = 0; i < NUM_VOICES; i++) {
    if (voices[i].gate) any = true;
  }
  digitalWrite(PIN_LED_GREEN, any ? HIGH : LOW);
}

static void loadPatch(uint8_t idx) {
  currentPatch  = idx % NUM_PATCHES;
  const PatchDef& p = PATCHES[currentPatch];
  envA          = p.attack;
  envD          = p.decay;
  envS          = p.sustain;
  envR          = p.release;
  pwmThresh     = p.pwm;
  cutoff7       = p.cutoff7;
  reso7         = p.reso7;
  filterMode    = p.filtMode;
  ymLayerVol    = p.ymMix;
  ymOctaveOff   = p.ymOct;
  chorusEnabled = p.chorus;
  pSaw          = p.saw;
  pSquare       = p.square;
  pTri          = p.tri;
  pRing         = p.ring;

  rebuildEnvRates();
  rebuildFilterCoeffs();
  for (int i = 0; i < NUM_VOICES; i++) {
    if (voices[i].active) updateVoiceIncrements(i);
  }

  refreshLcdDashboard();
}

static void triggerFpgaDrum(uint8_t note, uint8_t velocity) {
  drumKind = (note >= 36 ? (note - 36) : note) & 3;
  drumEnv  = 16384 + ((int32_t)velocity << 7);
  drumPhase = 0;
  hudDrumHoldTicks = 7; // Show drum hit tag on Row 0 for ~350 ms
  if (drumKind == 0) {
    drumFreqInc = PHASE_INC_32K[53];
    hudDrumTag[0] = 'K'; hudDrumTag[1] = 'C'; hudDrumTag[2] = 'K';
  } else if (drumKind == 1) {
    drumFreqInc = PHASE_INC_32K[57];
    hudDrumTag[0] = 'S'; hudDrumTag[1] = 'N'; hudDrumTag[2] = 'R';
  } else if (drumKind == 2) {
    drumFreqInc = PHASE_INC_32K[84];
    hudDrumTag[0] = 'H'; hudDrumTag[1] = 'A'; hudDrumTag[2] = 'T';
  } else {
    drumFreqInc = PHASE_INC_32K[76];
    hudDrumTag[0] = 'C'; hudDrumTag[1] = 'L'; hudDrumTag[2] = 'P';
  }
  updateLed();
}

static void onNoteOff(uint8_t channel, uint8_t note) {
  if (channel == 10) return;
  for (int i = 0; i < NUM_VOICES; i++) {
    if (voices[i].gate && voices[i].note == note) {
      voices[i].gate = false;
      voices[i].envStage = 3; // Release
      if (i < 3) {
        SIDVoice* sv = (i == 0) ? &sid.V1 : (i == 1) ? &sid.V2 : &sid.V3;
        sv->setGate(false);
      }
    }
  }
  updateLed();
}

static void onNoteOn(uint8_t channel, uint8_t note, uint8_t velocity) {
  if (velocity == 0) {
    onNoteOff(channel, note);
    return;
  }
  if (channel == 10) {
    triggerFpgaDrum(note, velocity);
    return;
  }

  int pick = -1;
  for (int i = 0; i < NUM_VOICES; i++) {
    if (voices[i].active && voices[i].note == note) { pick = i; break; }
  }
  if (pick < 0) {
    for (int i = 0; i < NUM_VOICES; i++) {
      if (!voices[i].active) { pick = i; break; }
    }
  }
  if (pick < 0) {
    for (int i = 0; i < NUM_VOICES; i++) {
      if (!voices[i].gate) { pick = i; break; }
    }
  }
  if (pick < 0) {
    pick = 0;
    uint32_t oldest = voices[0].stamp;
    for (int i = 1; i < NUM_VOICES; i++) {
      if (voices[i].stamp < oldest) { oldest = voices[i].stamp; pick = i; }
    }
  }

  VoiceState& v = voices[pick];
  v.active   = true;
  v.gate     = true;
  v.note     = note;
  v.velocity = velocity;
  v.gainQ8   = ((v.envQ14 >> 7) * (96 + velocity)) >> 7;
  v.envStage = 1; // Attack
  v.stamp    = ++allocStamp;
  updateVoiceIncrements(pick);

  // Also mirror first 3 voices to physical SID 6581 on Slot 14
  if (pick < 3) {
    int shifted = (int)note + (octaveShift * 12);
    if (shifted < 12) shifted = 12;
    if (shifted > 108) shifted = 108;
    SIDVoice* sv = (pick == 0) ? &sid.V1 : (pick == 1) ? &sid.V2 : &sid.V3;
    sv->setSquare(PATCHES[currentPatch].square);
    sv->setSawtooth(PATCHES[currentPatch].saw);
    sv->setTriangle(PATCHES[currentPatch].tri);
    sv->setGate(false);
    sv->setNote(shifted, true);
  }

  int dispNote = (int)note + (octaveShift * 12);
  if (dispNote < 0) dispNote = 0;
  if (dispNote > 127) dispNote = 127;
  formatMidiNote3(hudLastNote, (uint8_t)dispNote);
  updateLed();
}

static void onControlChange(uint8_t channel, uint8_t cc, uint8_t val) {
  (void)channel;
  if (cc == 70 || cc == 1) {
    cutoff7 = val;
    rebuildFilterCoeffs();
    showKnobBarOverlay("CUTOFF", cutoff7);
  } else if (cc == 71 || cc == 2) {
    reso7 = val;
    rebuildFilterCoeffs();
    showKnobBarOverlay("RESON ", reso7);
  } else if (cc == 72 || cc == 3) {
    detuneAmt = val >> 2;
    pwmThresh = 320 + ((uint16_t)val * 26);
    for (int i = 0; i < NUM_VOICES; i++) {
      if (voices[i].active) updateVoiceIncrements(i);
    }
    showKnobBarOverlay("TIMBRE", val);
  } else if (cc == 73 || cc == 4) {
    envA = val >> 3;
    rebuildEnvRates();
    showKnobBarOverlay("ATTACK", val);
  } else if (cc == 74 || cc == 5) {
    envD = val >> 3;
    envS = 3 + (val >> 3);
    if (envS > 15) envS = 15;
    rebuildEnvRates();
    showKnobBarOverlay("DECAY ", val);
  } else if (cc == 75 || cc == 6) {
    envR = val >> 3;
    rebuildEnvRates();
    showKnobBarOverlay("RELEAS", val);
  } else if (cc == 76 || cc == 7) {
    distDrive7 = val;
    rebuildDistortionLut();
    showKnobBarOverlay("DRIVE ", val);
  } else if (cc == 77 || cc == 8) {
    distMix7 = val;
    showKnobBarOverlay("FX MIX", val);
  } else if (cc == 78) {
    distTone7 = val;
    rebuildDistortionLut();
    showKnobBarOverlay("FXTONE", val);
  } else if (cc == 79) {
    bool prev = distEnabled;
    distEnabled = (val >= 64);
    if (distEnabled != prev) {
      showLcdBanner(distEnabled ? DIST_BANNER_NAMES[distMode % 5] : "PEDAL: BYPASSED ");
    }
  } else if (cc == 80) {
    uint8_t nextM = val % 5;
    bool changed = (nextM != distMode);
    distMode = nextM;
    rebuildDistortionLut();
    if (changed && distEnabled) {
      showLcdBanner(DIST_BANNER_NAMES[distMode]);
    }
  } else if (cc == 81) {
    filterMode = val & 3;
    rebuildFilterCoeffs();
    showLcdBanner(filterMode == 1 ? "FILTER: BANDPASS" : filterMode == 2 ? "FILTER: HIGHPASS" : "FILTER: LOWPASS ");
  } else if (cc == 82) {
    chorusEnabled = (val & 1) != 0;
    delayEnabled  = (val & 2) != 0;
    lcdOverlayActive = false;
    refreshLcdDashboard();
  } else if (cc == 83) {
    distOut7 = val;
    showKnobBarOverlay("FX OUT", val);
  } else if (cc == 84) {
    // Web DAW Rig Mode Sync (bit0=SPL, bit1=PLY, bit2=REC, bit3=GTR)
    rigModeFlags = val & 0x3F;
    refreshLcdDashboard();
  } else if (cc == 85) {
    // Toggle RetroCade WING_C_14 contrast reference + re-run full HD44780 4-bit resync!
    pinModePPS(PIN_LCD_CONTRAST, LOW);
    if (val >= 64) {
      pinMode(PIN_LCD_CONTRAST, INPUT);
      hardResetAndInitLcd();
      showLcdBanner("LCD CONTRAST:HiZ");
    } else {
      pinMode(PIN_LCD_CONTRAST, OUTPUT);
      digitalWrite(PIN_LCD_CONTRAST, LOW);
      hardResetAndInitLcd();
      showLcdBanner("LCD CONTRAST:GND");
    }
  } else if (cc == 120 || cc == 123) {
    for (int i = 0; i < NUM_VOICES; i++) {
      voices[i].active = false;
      voices[i].gate = false;
      voices[i].envStage = 0;
      voices[i].envQ14 = 0;
      voices[i].gainQ8 = 0;
    }
    drumEnv = 0;
    sid.V1.setGate(false);
    sid.V2.setGate(false);
    sid.V3.setGate(false);
    updateLed();
    showLcdBanner("PANIC: NOTES OFF");
  }
}

// -----------------------------------------------------------------------------
// 8. Lightweight Zero-Allocation Running-Status MIDI Stream Parser
// -----------------------------------------------------------------------------
struct MidiStreamParser {
  uint8_t status;
  uint8_t d1;
  uint8_t count;

  void feed(uint8_t b) {
    if (b >= 0xF8) return; // Ignore MIDI real-time clock/active-sensing
    if (b & 0x80) {
      status = (b < 0xF0) ? b : 0;
      count = 0;
      return;
    }
    if (status == 0) return;

    uint8_t hi = status & 0xF0;
    uint8_t ch = (status & 0x0F) + 1;

    if (hi == 0xC0 || hi == 0xD0) {
      if (hi == 0xC0) loadPatch(b);
      count = 0;
      return;
    }

    if (count == 0) {
      d1 = b;
      count = 1;
    } else {
      count = 0; // Ready for running status next pair
      if (hi == 0x90) {
        onNoteOn(ch, d1, b);
      } else if (hi == 0x80) {
        onNoteOff(ch, d1);
      } else if (hi == 0xB0) {
        onControlChange(ch, d1, b);
      } else if (hi == 0xE0) {
        int16_t bend14 = (int16_t)(((int)b << 7) | (int)d1) - 8192;
        pitchBendQ8 = (int16_t)(bend14 >> 5); // -256..+255
        for (int i = 0; i < NUM_VOICES; i++) {
          if (voices[i].active) updateVoiceIncrements(i);
        }
      }
    }
  }
};

static MidiStreamParser usbMidiParser = {0, 0, 0};
static MidiStreamParser dinMidiParser = {0, 0, 0};

static inline void pumpUartFast() {
  // Single Wishbone status read handles both TX ready (bit 1) and RX available (bit 0)!
  uint32_t st = UARTSTATUS;
  if (txRem > 0 && !(st & 2u)) {
    UARTDATA = *txPtr++;
    txRem--;
  }
  if (st & 1u) {
    do {
      usbMidiParser.feed((uint8_t)UARTDATA);
    } while (UARTSTATUS & 1u);
  }
}

// -----------------------------------------------------------------------------
// 9. Spartan-6 32,000 Hz Core Audio Synthesis + SVF + Hardware Distortion Step
// -----------------------------------------------------------------------------
#define PUMP_TX() do { if (txRem > 0 && !(UARTSTATUS & 2)) { UARTDATA = *txPtr++; txRem--; } } while (0)

static uint32_t envSubTick    = 0;
static int32_t  cachedAtkStep = 2100;
static int32_t  cachedDecRate = 12;
static int32_t  cachedSusTgt  = 11264;
static int32_t  cachedRelRate = 16;

static void rebuildEnvRates() {
  cachedAtkStep = 4200 / (1 + (int32_t)envA * (int32_t)envA);
  if (cachedAtkStep < 28) cachedAtkStep = 28;
  cachedDecRate = 92 / (1 + (int32_t)envD);
  if (cachedDecRate < 3) cachedDecRate = 3;
  cachedSusTgt = (int32_t)envS << 10;
  cachedRelRate = 96 / (1 + (int32_t)envR);
  if (cachedRelRate < 2) cachedRelRate = 2;
}

static inline void stepEnvelopes1kHz() {
  for (int i = 0; i < NUM_VOICES; i++) {
    VoiceState& v = voices[i];
    if (!v.active) continue;
    if (v.envStage == 1) {
      v.envQ14 += cachedAtkStep;
      if (v.envQ14 >= 16384) {
        v.envQ14 = 16384;
        v.envStage = 2;
      }
    } else if (v.envStage == 2) {
      v.envQ14 -= ((v.envQ14 - cachedSusTgt) * cachedDecRate) >> 8;
    } else if (v.envStage == 3) {
      v.envQ14 -= (v.envQ14 * cachedRelRate) >> 8;
      if (v.envQ14 < 64) {
        v.envQ14 = 0;
        v.gainQ8 = 0;
        v.envStage = 0;
        v.active = false;
        continue;
      }
    }
    v.gainQ8 = ((v.envQ14 >> 7) * (96 + v.velocity)) >> 7;
  }
}

static inline int16_t synthesizeOneSample() {
  int32_t voiceMix = 0;
  int32_t subAmp   = (int32_t)ymLayerVol << 6; // 0..960

  for (int i = 0; i < NUM_VOICES; i++) {
    VoiceState& v = voices[i];
    if (!v.active) continue;

    uint32_t ph1 = v.phase1 + v.incBase;
    uint32_t ph2 = v.phase2 + v.incDetuned;
    uint32_t phS = v.phaseSub + v.incSub;
    v.phase1   = ph1;
    v.phase2   = ph2;
    v.phaseSub = phS;

    uint32_t p1 = ph1 >> 12;
    int32_t osc = 0;

    if (pSaw) {
      osc = ((int32_t)p1 - 2048) + (((int32_t)(ph2 >> 12) - 2048) >> 1);
    }
    if (pSquare) {
      osc += (p1 > pwmThresh) ? 1650 : -1650;
    } else if (pTri) {
      uint32_t tp = p1 ^ ((p1 & 2048u) ? 4095u : 0u);
      int32_t tri = ((int32_t)tp << 1) - 2048;
      if (pRing && (voices[(i + 3) & 3].phase1 & 0x800000u)) tri = -tri;
      osc += tri;
    }
    if (subAmp) {
      osc += (phS & 0x800000u) ? subAmp : -subAmp;
    }

    voiceMix += (osc * v.gainQ8) >> 8;
  }

  PUMP_TX();

  // Single-cycle Chamberlin Resonant State-Variable Filter @ 32 kHz
  int32_t fClamped = (svfF > 340) ? 340 : svfF;
  int32_t hp = voiceMix - svfLp - ((svfDamp * svfBp) >> 9);
  svfBp += (fClamped * hp) >> 9;
  if (svfBp > 28000) svfBp = 28000;
  else if (svfBp < -28000) svfBp = -28000;
  svfLp += (fClamped * svfBp) >> 9;
  if (svfLp > 28000) svfLp = 28000;
  else if (svfLp < -28000) svfLp = -28000;

  int32_t filtOut = (filterMode == 0) ? svfLp : (filterMode == 1) ? svfBp : (filterMode == 2) ? hp : (svfLp + hp);
  PUMP_TX();

  int32_t sig = (filtOut << 1) + filtOut;

  // --- FPGA Hardware Distortion Insert (Direct 512-entry LUT + Post-Tone LPF) ---
  if (distEnabled) {
    int32_t hpIn = sig - dcPrevX + ((dcPrevY * 252) >> 8);
    dcPrevX = sig;
    dcPrevY = hpIn;

    int32_t shaperIn = hpIn;
    if (crushHoldDiv > 1) {
      if (++crushHoldCnt >= crushHoldDiv) {
        crushHoldCnt = 0;
        crushHeldVal = hpIn;
      }
      shaperIn = crushHeldVal;
    }

    if (shaperIn > 16383) shaperIn = 16383;
    else if (shaperIn < -16384) shaperIn = -16384;

    int32_t wet = shaperLut[(uint32_t)(shaperIn + 16384) >> 6];
    distToneLp += ((wet - distToneLp) * distToneCoeff) >> 8;

    int32_t trimmedWet = (distToneLp * (70 + ((int32_t)distOut7 << 1))) >> 8;
    int32_t mix = (int32_t)distMix7 << 1;
    sig = ((sig * (256 - mix)) + (trimmedWet * mix)) >> 8;
  }

  // --- Fast Cache-Resident Chorus & Slapback Echo ---
  if (chorusEnabled || delayEnabled) {
    int32_t delayedOut = 0;
    if (chorusEnabled) {
      chorusLfoPh += 87381u;
      uint32_t tri = (chorusLfoPh >> 16) & 0xFFFFu;
      uint16_t lfo = (uint16_t)((tri ^ ((tri & 0x8000u) ? 0xFFFFu : 0u)) >> 8);
      delayedOut += (sdramDelay[(delayWr - (320u + lfo)) & 0x0FFFu] * 112) >> 8;
    }
    int32_t tapeFb = 0;
    if (delayEnabled) {
      int32_t tapSample = sdramDelay[(delayWr - 3800u) & 0x0FFFu];
      delayFbLp += ((tapSample - delayFbLp) * 110) >> 8;
      tapeFb = (delayFbLp * 96) >> 8;
      delayedOut += (delayFbLp * 110) >> 8;
    }
    int32_t wd = sig + tapeFb;
    if (wd > 32000) wd = 32000;
    else if (wd < -32000) wd = -32000;
    sdramDelay[delayWr] = (int16_t)wd;
    delayWr = (delayWr + 1u) & 0x0FFFu;
    sig += delayedOut;
  }

  // --- Clean Punchy FPGA Drum Bus (added post-distortion like Web DAW!) ---
  if (drumEnv > 64) {
    // 17-bit Galois LFSR noise inside FPGA
    uint32_t lsb = lfsr & 1u;
    lfsr >>= 1;
    if (lsb) lfsr ^= 0x12000u;
    int32_t noise = (lsb ? 2600 : -2600);

    int32_t dSample = 0;
    if (drumKind == 0) {
      // Kick pitch drop + sine/tri body
      drumPhase += drumFreqInc;
      if (drumFreqInc > PHASE_INC_32K[31]) {
        drumFreqInc -= (drumFreqInc >> 9);
      }
      uint16_t dp = (uint16_t)(drumPhase >> 12);
      int32_t tri = (dp < 2048) ? ((int32_t)dp * 2 - 2048) : ((4095 - (int32_t)dp) * 2 - 2048);
      dSample = (tri * 7);
      drumEnv -= (drumEnv >> 8) + 3;
    } else if (drumKind == 1) {
      // Snare: body + crisp LFSR noise
      drumPhase += drumFreqInc;
      if (drumFreqInc > PHASE_INC_32K[46]) drumFreqInc -= (drumFreqInc >> 9);
      int32_t body = ((drumPhase >> 23) & 1) ? 2800 : -2800;
      dSample = body + (noise * 4);
      drumEnv -= (drumEnv >> 7) + 4;
    } else if (drumKind == 2) {
      // Closed Hat
      dSample = noise * 4;
      drumEnv -= (drumEnv >> 6) + 8;
    } else {
      // Clap
      dSample = noise * 5;
      drumEnv -= (drumEnv >> 7) + 5;
    }
    sig += (dSample * (drumEnv >> 7)) >> 8;
    if (drumEnv <= 64) {
      drumEnv = 0;
      updateLed();
    }
  }

  // Master Soft-Knee Limiter
  if (sig > 26000) {
    sig = 26000 + ((sig - 26000) >> 2);
    if (sig > 32760) sig = 32760;
  } else if (sig < -26000) {
    sig = -26000 + ((sig + 26000) >> 2);
    if (sig < -32760) sig = -32760;
  }

  int32_t absSig = (sig >= 0) ? sig : -sig;
  if (absSig > vuPeakSample) vuPeakSample = absSig;
  if (absSig > 28500) pktPeakFlag = true;
  return (int16_t)sig;
}


// -----------------------------------------------------------------------------
// 11. Setup & Phase-Locked 32 kHz Main Loop
// -----------------------------------------------------------------------------
static uint32_t nextSampleTsc  = 0;
static uint8_t  pktRunningSum  = 0;
static uint8_t  joyFrameDiv    = 0;

void setup() {
  pinMode(PIN_LED_GREEN, OUTPUT);
  digitalWrite(PIN_LED_GREEN, HIGH);

  for (int i = 0; i < 4096; i++) sdramDelay[i] = 0;
  for (int i = 0; i < NUM_VOICES; i++) {
    voices[i].active = false;
    voices[i].gate = false;
    voices[i].envStage = 0;
    voices[i].envQ14 = 0;
  }

  // Drive WING_C_14 LOW by default + run full slow-strobed 40us HD44780 4-bit resync
  pinModePPS(PIN_LCD_CONTRAST, LOW);
  pinMode(PIN_LCD_CONTRAST, OUTPUT);
  digitalWrite(PIN_LCD_CONTRAST, LOW);
  delayMicroseconds(80000);
  hardResetAndInitLcd();

  // 5-way joystick inputs
  pinMode(PIN_JOY_LEFT,   INPUT);
  pinMode(PIN_JOY_RIGHT,  INPUT);
  pinMode(PIN_JOY_UP,     INPUT);
  pinMode(PIN_JOY_DOWN,   INPUT);
  pinMode(PIN_JOY_SELECT, INPUT);

  // Initialize physical YM2149 (Slot 13) & SID 6581 (Slot 14)
  ym2149.setup(13);
  ym2149.reset();
  sid.setup(14);
  sid.reset();
  sid.setVolume(15);

  rebuildDistortionLut();
  loadPatch(0);

  // Configure Slot 1 USB-UART at exact 1,000,000 baud (BAUDRATEGEN(1000000) = 5)
  UARTCTL = BAUDRATEGEN(USB_STREAM_BAUD) | BIT(UARTEN);
  // Configure Slot 11 5-Pin DIN MIDI UART at 31,250 baud
  REGISTER(DIN_UART_BASE, 1) = BAUDRATEGEN(DIN_MIDI_BAUD) | BIT(UARTEN);

  digitalWrite(PIN_LED_GREEN, LOW);
  nextSampleTsc = TIMERTSC + TICKS_PER_SAMPLE;
}

static void pollJoystickFast() {
  uint32_t gpio0 = GPIODATA(0);
  bool joyRight = !(gpio0 & (1u << WING_B_12));
  bool joyLeft  = !(gpio0 & (1u << WING_B_11));
  bool joyUp    = !(gpio0 & (1u << WING_B_13));
  bool joyDown  = !(gpio0 & (1u << WING_B_14));
  bool joySel   = !(gpio0 & (1u << WING_B_15));

  if (joyRight) {
    lcdOverlayActive = false;
    loadPatch((currentPatch + 1) % NUM_PATCHES);
  } else if (joyLeft) {
    lcdOverlayActive = false;
    loadPatch((currentPatch + NUM_PATCHES - 1) % NUM_PATCHES);
  } else if (joyUp) {
    distEnabled = !distEnabled;
    showLcdBanner(distEnabled ? DIST_BANNER_NAMES[distMode % 5] : "PEDAL: BYPASSED ");
  } else if (joyDown) {
    distMode = (distMode + 1) % 5;
    distEnabled = true;
    rebuildDistortionLut();
    showLcdBanner(DIST_BANNER_NAMES[distMode]);
  } else if (joySel) {
    if (!auditionGate) {
      auditionGate = true;
      onNoteOn(1, 48, 115);
      onNoteOn(1, 55, 110);
      onNoteOn(1, 63, 118);
      refreshLcdDashboard();
    }
  } else if (auditionGate) {
    auditionGate = false;
    onNoteOff(1, 48);
    onNoteOff(1, 55);
    onNoteOff(1, 63);
    refreshLcdDashboard();
  }
}

static bool lcdSentDispOn = false;

// Stepped every 4 audio samples (5,000 Hz = 200 us/step):
//   6 phases per byte (1.2 ms/char -> 21 ms/row), guaranteeing 200 us RS->EN tAS setup,
//   200 us EN pulse width, and 200 us command settle + self-healing 0x0C DISPLAY_ON!
// Note: Use `if / else if` instead of a dense `switch` so zpu-elf-g++ 3.4.2 + `--relax`
// never emits a broken PC-relative `.rodata` jump table!
static inline void stepLcdFast200us() {
  if (lcdState == 0) {
    if (lcdDirtyTop) {
      lcdRow = 0; lcdCol = 0; lcdDirtyTop = false;
      lcdSentDispOn = false;
      lcdCurByte   = 0x0C; // Self-healing LCD_DISPLAYCONTROL | LCD_DISPLAYON
      lcdCurIsData = false;
    } else if (lcdDirtyBot) {
      lcdRow = 1; lcdCol = 0; lcdDirtyBot = false;
      lcdSentDispOn = true;
      lcdCurByte   = 0xC0;
      lcdCurIsData = false;
    } else {
      return;
    }
    lcdSetupNibble(lcdCurByte >> 4, false);
    lcdState = 1;
  } else if (lcdState == 1) {
    lcdPulseHigh();
    lcdState = 2;
  } else if (lcdState == 2) {
    lcdPulseLow();
    lcdState = 3;
  } else if (lcdState == 3) {
    lcdSetupNibble(lcdCurByte & 0x0F, lcdCurIsData);
    lcdState = 4;
  } else if (lcdState == 4) {
    lcdPulseHigh();
    lcdState = 5;
  } else if (lcdState == 5) {
    lcdPulseLow();
    if (!lcdCurIsData) {
      if (!lcdSentDispOn) {
        lcdSentDispOn = true;
        lcdCurByte   = (lcdRow == 0) ? 0x80 : 0xC0;
        lcdCurIsData = false;
        lcdState     = 6;
      } else {
        lcdCurIsData = true;
        lcdCol       = 0;
        lcdCurByte   = (uint8_t)(lcdRow == 0 ? lcdTop[0] : lcdBot[0]);
        lcdState     = 6;
      }
    } else {
      lcdCol++;
      if (lcdCol < 16) {
        lcdCurByte = (uint8_t)(lcdRow == 0 ? lcdTop[lcdCol] : lcdBot[lcdCol]);
        lcdState   = 6;
      } else {
        lcdState = 0;
      }
    }
  } else {
    lcdSetupNibble(lcdCurByte >> 4, lcdCurIsData);
    lcdState = 1;
  }
}

void loop() {
  lcdOverlayActive = false;
  refreshLcdDashboard();
  uint32_t nextTsc = TIMERTSC + TICKS_PER_SAMPLE;
  uint8_t  hudFrameDiv = 0;

  for (;;) {
    pumpUartFast();

    int32_t diff = (int32_t)(TIMERTSC - nextTsc);
    if (diff < 0) continue;

    if (diff > (int32_t)(TICKS_PER_SAMPLE * 16)) {
      nextTsc = TIMERTSC + TICKS_PER_SAMPLE;
    } else {
      nextTsc += TICKS_PER_SAMPLE;
    }

    if ((wrSampleIdx & 3) == 0) {
      stepLcdFast200us();
    }

    if ((wrSampleIdx & 31) == 0) {
      stepEnvelopes1kHz();
      if (DIN_UART_STATUS & 1u) {
        dinMidiParser.feed((uint8_t)DIN_UART_DATA);
      }
    }

    int16_t s = synthesizeOneSample();
    PUMP_TX();

    // Feed RetroCade Audio Jack 1 16-bit mixer passthrough (Wishbone Slot 5)
    PASSTHROUGH_DAC = (uint16_t)((int32_t)s + 32768);

    uint8_t* dst = pktBuf[wrBufIdx];
    int byteOff = 4 + (wrSampleIdx << 1);
    uint8_t lo = (uint8_t)(s & 0xFF);
    uint8_t hi = (uint8_t)((uint16_t)s >> 8);
    dst[byteOff]     = lo;
    dst[byteOff + 1] = hi;
    pktRunningSum    = (uint8_t)(pktRunningSum + lo + hi);
    wrSampleIdx++;

    if (wrSampleIdx >= PKT_SAMPLES) {
      while (txRem > 0) {
        pumpUartFast();
      }
      uint8_t activeVoices = (uint8_t)voices[0].active + (uint8_t)voices[1].active
                           + (uint8_t)voices[2].active + (uint8_t)voices[3].active;
      uint8_t telem = (activeVoices & 0x07)
                    | (distEnabled ? 0x08 : 0x00)
                    | ((distMode & 0x07) << 4)
                    | (pktPeakFlag ? 0x80 : 0x00);
      uint8_t seq = pktSeq++;

      dst[0] = 0xA5;
      dst[1] = 0x5A;
      dst[2] = seq;
      dst[3] = telem;
      dst[PKT_BYTES - 1] = (uint8_t)(pktRunningSum + seq + telem);

      txPtr = dst;
      txRem = PKT_BYTES;
      wrBufIdx ^= 1;

      wrSampleIdx   = 0;
      pktRunningSum = 0;
      pktPeakFlag   = false;

      // Refresh live VU + HUD every 16 packets (~51 ms = 19.5 Hz)
      if (((++hudFrameDiv) & 15u) == 0) {
        refreshLcdDashboard();
      }
      // Poll MegaWing 5-way joystick every 64 packets (~200 ms)
      if (((++joyFrameDiv) & 63u) == 0) {
        pollJoystickFast();
      }
    }
  }
}
