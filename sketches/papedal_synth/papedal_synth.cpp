// sketches/papedal_synth/papedal_synth.cpp
// Step 4.2 + 4.3 Dual-MIDI Polyphonic RetroCade Synth for Akai MPK mini 3 + Raspberry Pi 4
//   - USB MIDI (/dev/papilio-tty, FT2232D Ch B) : 115,200 baud, Use1ByteParsing = false
//   - 5-Pin DIN MIDI (Wishbone Slot 11, WC0/WC1):  31,250 baud, Use1ByteParsing = false
//   - 3-Voice Polyphonic C64 MOS 6581 SID (Slot 14) + 3-Voice Yamaha YM2149 Layer & Drums (Slot 13)
//   - MPK mini 3 Q-Link Knobs (both CC 70..77 default & CC 1..8) + Pads (Ch 10 drums + Program Change)
//   - 16x2 LCD live patch/note/CC readout + 5-Way MegaWing Joystick patch/octave/audition control

#include <Arduino.h>
#include <LiquidCrystal.h>
#include <YM2149.h>
#include <SID.h>
#include <MIDI.h>

// CRITICAL: Use explicit ZPUino::WishboneSlot(11) so HardwareSerial binds Wishbone Slot 11
// rather than scanning for an 11th UART instance!
HardwareSerial DinSerial(ZPUino::WishboneSlot(11));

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

// RetroCade MegaWing 16x2 LCD & 5-Way Joystick pins
LiquidCrystal lcd(WING_B_10, WING_B_9, WING_B_8, WING_B_7, WING_B_6, WING_B_5, WING_B_4);

const int PIN_JOY_LEFT     = WING_B_11;
const int PIN_JOY_RIGHT    = WING_B_12;
const int PIN_JOY_UP       = WING_B_13;
const int PIN_JOY_DOWN     = WING_B_14;
const int PIN_JOY_SELECT   = WING_B_15;
const int PIN_LCD_CONTRAST = WING_C_14;
const int PIN_LED_GREEN    = FPGA_LED_PIN;

YM2149 ym2149;
SID    sid;

struct PatchDef {
  const char* name;
  byte attack;
  byte decay;
  byte sustain;
  byte release;
  bool square;
  bool saw;
  bool tri;
  bool ring;
  bool sync;
  int  pwm;
  int  cutoff;     // 11-bit (0..2047)
  byte resonance;  // 4-bit (0..15)
  byte filtMode;   // 0=LP, 1=BP, 2=HP, 3=LP+HP
  byte ymMix;      // 0..15 (YM2149 layer volume)
  int  ymOctShift; // -12 = sub-octave, 0 = unison
};

const int NUM_PATCHES = 6;
const PatchDef PATCHES[NUM_PATCHES] = {
  // name             A   D   S   R  sq     saw    tri    ring   sync   pwm   cut  res mode ym  oct
  { "0:C64 PWM Lead", 0,  7, 11,  5, true,  false, false, false, false, 1600, 950, 10, 0,   10, -12 },
  { "1:SID SawBrass", 2,  8, 12,  6, false, true,  false, false, false, 2048, 720,  8, 0,    0,   0 },
  { "2:ChipArpLayer", 0,  5,  9,  4, true,  true,  false, false, false, 1024, 1400, 6, 0,   13,   0 },
  { "3:SID AcidReso", 0,  6,  4,  3, false, true,  false, false, false, 2048, 420, 14, 0,    9, -12 },
  { "4:SID RingBell", 0, 10,  0,  9, false, false, true,  true,  false, 2048, 1800, 3, 1,    8,  12 },
  { "5:YM ArcadePly", 0,  4,  0,  2, false, false, false, false, false, 2048, 1600, 0, 0,   14,   0 }
};

// Live synth state
byte currentPatch = 0;
int  octaveShift  = 0; // -2..+2 octaves via joystick Up/Down
int  filterCutoff = 950;
byte filterRes    = 10;
byte filterMode   = 0; // 0=LP, 1=BP, 2=HP, 3=Notch
int  pulseWidth   = 1600;
byte envA = 0, envD = 7, envS = 11, envR = 5;
byte ymLayerVol   = 10;
int  ymOctaveOff  = -12;

// 3-voice polyphonic allocator state
byte voiceNote[3]   = { 0, 0, 0 };
bool voiceActive[3] = { false, false, false };
unsigned long voiceStamp[3] = { 0, 0, 0 };
unsigned long allocCounter  = 0;

// YM2149 chiptune drum decay state (Voice 3 doubles as drum channel when hit)
unsigned long drumEndMs = 0;
bool drumActive = false;

// Deferred LCD state (keeps MIDI loop < 100 us)
bool lcdDirtyTop = true;
bool lcdDirtyBot = true;
char lcdTop[17]  = "0:C64 PWM Lead  ";
char lcdBot[17]  = "MPK->115k Ready!";
unsigned long lastLcdRefreshMs = 0;
unsigned long lastJoyPollMs    = 0;
bool auditionGate = false;

SIDVoice* sidVoicePtr(int idx) {
  if (idx == 0) return &sid.V1;
  if (idx == 1) return &sid.V2;
  return &sid.V3;
}

YMVoice* ymVoicePtr(int idx) {
  if (idx == 0) return &ym2149.V1;
  if (idx == 1) return &ym2149.V2;
  return &ym2149.V3;
}

void copyPadded16(char* dst, const char* src) {
  bool ended = false;
  for (int i = 0; i < 16; i++) {
    if (!ended && src[i] != '\0') {
      dst[i] = src[i];
    } else {
      ended = true;
      dst[i] = ' ';
    }
  }
  dst[16] = '\0';
}

void setBotText(const char* prefix, int val) {
  copyPadded16(lcdBot, prefix);
  bool neg = (val < 0);
  unsigned int u = neg ? (unsigned int)(-val) : (unsigned int)val;
  char digits[6];
  int dlen = 0;
  if (u == 0) {
    digits[dlen++] = '0';
  } else {
    while (u > 0 && dlen < 5) {
      digits[dlen++] = (char)('0' + (u % 10));
      u /= 10;
    }
  }
  if (neg && dlen < 5) {
    digits[dlen++] = '-';
  }
  int pos = 15;
  for (int i = 0; i < dlen && pos >= 11; i++) {
    lcdBot[pos--] = digits[i];
  }
  while (pos >= 11) {
    lcdBot[pos--] = ' ';
  }
  lcdDirtyBot = true;
}

// Write SID filter registers directly (avoids big-endian C++ bitfield pitfalls on ZPU)
void updateSidFilter() {
  // 0x15: FC_LOW (bits 2:0), 0x16: FC_HI (bits 10:3)
  sid.writeData(SID_ADDR_FILTER_FC_LOW, (unsigned char)(filterCutoff & 0x07));
  sid.writeData(SID_ADDR_FILTER_FC_HI,  (unsigned char)((filterCutoff >> 3) & 0xFF));

  // 0x17: RES (bits 7:4) | FILT_V3..V1 (bits 2:0 = 0x07 routes all 3 SID voices through filter)
  unsigned char resFilt = (unsigned char)(((filterRes & 0x0F) << 4) | 0x07);
  sid.writeData(SID_ADDR_FILTER_RES_FILT, resFilt);

  // 0x18: Mode bits (LP=0x10, BP=0x20, HP=0x40) | Master Volume (0x0F)
  unsigned char modeBits = 0x10; // LP
  if (filterMode == 1) modeBits = 0x20;      // BP
  else if (filterMode == 2) modeBits = 0x40; // HP
  else if (filterMode == 3) modeBits = 0x50; // LP + HP notch
  sid.writeData(SID_ADDR_FILTER_MODE_VOL, (unsigned char)(modeBits | 0x0F));
}

void applyVoiceParams() {
  const PatchDef& p = PATCHES[currentPatch];
  for (int i = 0; i < 3; i++) {
    SIDVoice* sv = sidVoicePtr(i);
    sv->setEnvelopeAttack(envA);
    sv->setEnvelopeDecay(envD);
    sv->setEnvelopeSustain(envS);
    sv->setEnvelopeRelease(envR);
    sv->setPWLo((byte)(pulseWidth & 0xFF));
    sv->setPWHi((byte)((pulseWidth >> 8) & 0x0F));
    sv->setNoise(false);
    sv->setSquare(p.square);
    sv->setSawtooth(p.saw);
    sv->setTriangle(p.tri);
    sv->setRingMod(p.ring);
    sv->setSync(p.sync);

    YMVoice* yv = ymVoicePtr(i);
    yv->setNoise(false);
    yv->setEnvelope(false);
    yv->setTone(ymLayerVol > 0);
    if (!voiceActive[i]) {
      yv->setVolume(0);
    } else {
      yv->setVolume(ymLayerVol);
    }
  }
}

void loadPatch(byte idx) {
  currentPatch = idx % NUM_PATCHES;
  const PatchDef& p = PATCHES[currentPatch];
  envA         = p.attack;
  envD         = p.decay;
  envS         = p.sustain;
  envR         = p.release;
  pulseWidth   = p.pwm;
  filterCutoff = p.cutoff;
  filterRes    = p.resonance;
  filterMode   = p.filtMode;
  ymLayerVol   = p.ymMix;
  ymOctaveOff  = p.ymOctShift;

  applyVoiceParams();
  updateSidFilter();

  copyPadded16(lcdTop, p.name);
  lcdDirtyTop = true;
}

void updateLed() {
  bool any = voiceActive[0] || voiceActive[1] || voiceActive[2] || drumActive;
  digitalWrite(PIN_LED_GREEN, any ? HIGH : LOW);
}

void triggerYmDrum(byte note, byte velocity) {
  // Chiptune percussion on YM2149 Voice 3 (noise + tone burst)
  drumActive = true;
  byte kind = note % 4;
  ym2149.V3.setEnvelope(false);
  if (kind == 0) {
    // Kick: low square punch + low noise
    ym2149.V3.setTone(true);
    ym2149.V3.setNoise(true);
    ym2149.V3.setNoiseFrequency(28);
    ym2149.V3.setNote(36, 1);
    ym2149.V3.setVolume(15);
    drumEndMs = millis() + 75;
    setBotText("PAD: ChipKick", note);
  } else if (kind == 1) {
    // Snare: mid noise + body
    ym2149.V3.setTone(true);
    ym2149.V3.setNoise(true);
    ym2149.V3.setNoiseFrequency(14);
    ym2149.V3.setNote(52, 1);
    ym2149.V3.setVolume(15);
    drumEndMs = millis() + 95;
    setBotText("PAD: ChipSnare", note);
  } else if (kind == 2) {
    // Closed Hat: crisp high noise
    ym2149.V3.setTone(false);
    ym2149.V3.setNoise(true);
    ym2149.V3.setNoiseFrequency(3);
    ym2149.V3.setVolume(14);
    drumEndMs = millis() + 45;
    setBotText("PAD: ChipHat", note);
  } else {
    // Arcade Laser / Tom
    ym2149.V3.setTone(true);
    ym2149.V3.setNoise(false);
    ym2149.V3.setNote(72, 1);
    ym2149.V3.setVolume(15);
    drumEndMs = millis() + 90;
    setBotText("PAD: ChipZap", note);
  }
  updateLed();
}

void onNoteOn(byte channel, byte note, byte velocity) {
  if (velocity == 0) {
    // Treat NoteOn vel=0 as NoteOff
    for (int i = 0; i < 3; i++) {
      if (voiceActive[i] && voiceNote[i] == note) {
        voiceActive[i] = false;
        sidVoicePtr(i)->setGate(false);
        ymVoicePtr(i)->setVolume(0);
        ymVoicePtr(i)->setNote(128, 1);
      }
    }
    updateLed();
    return;
  }

  // Channel 10 = MPK mini drum pads
  if (channel == 10) {
    triggerYmDrum(note, velocity);
    return;
  }

  int shifted = (int)note + (octaveShift * 12);
  if (shifted < 12) shifted = 12;
  if (shifted > 108) shifted = 108;

  // Find retrigger match, free voice, or oldest voice (steal)
  int pick = -1;
  for (int i = 0; i < 3; i++) {
    if (voiceActive[i] && voiceNote[i] == note) {
      pick = i;
      break;
    }
  }
  if (pick < 0) {
    for (int i = 0; i < 3; i++) {
      if (!voiceActive[i]) {
        pick = i;
        break;
      }
    }
  }
  if (pick < 0) {
    pick = 0;
    unsigned long oldest = voiceStamp[0];
    for (int i = 1; i < 3; i++) {
      if (voiceStamp[i] < oldest) {
        oldest = voiceStamp[i];
        pick = i;
      }
    }
  }

  voiceNote[pick]   = note;
  voiceActive[pick] = true;
  voiceStamp[pick]  = ++allocCounter;

  const PatchDef& p = PATCHES[currentPatch];
  if (p.square || p.saw || p.tri) {
    SIDVoice* sv = sidVoicePtr(pick);
    sv->setGate(false); // clean retrigger edge for SID ADSR
    sv->setNote(shifted, true);
  }

  if (ymLayerVol > 0 && !(pick == 2 && drumActive)) {
    int ymNote = shifted + ymOctaveOff;
    if (ymNote < 12) ymNote = 12;
    if (ymNote > 115) ymNote = 115;
    YMVoice* yv = ymVoicePtr(pick);
    yv->setNoise(false);
    yv->setTone(true);
    yv->setNote(ymNote, true);
    byte velScaled = (byte)(((int)ymLayerVol * (64 + (velocity >> 1))) >> 7);
    if (velScaled > 15) velScaled = 15;
    yv->setVolume(velScaled);
  }

  setBotText("NoteOn Ch1", shifted);
  updateLed();
}

void onNoteOff(byte channel, byte note, byte velocity) {
  if (channel == 10) return;
  for (int i = 0; i < 3; i++) {
    if (voiceActive[i] && voiceNote[i] == note) {
      voiceActive[i] = false;
      sidVoicePtr(i)->setGate(false);
      if (!(i == 2 && drumActive)) {
        ymVoicePtr(i)->setVolume(0);
        ymVoicePtr(i)->setNote(128, 1);
      }
    }
  }
  updateLed();
}

void onControlChange(byte channel, byte cc, byte value) {
  // Support both Akai MPK mini Mk3 factory Q-Link CCs (70..77) AND classic CCs (1..8)
  if (cc == 70 || cc == 1 || cc == 74) {
    // K1 / Mod Joystick: SID 11-bit Resonant Filter Cutoff (64..2047)
    filterCutoff = 64 + ((int)value * 15);
    if (filterCutoff > 2047) filterCutoff = 2047;
    updateSidFilter();
    setBotText("K1 Cutoff", filterCutoff);
  } else if (cc == 71 || cc == 2) {
    // K2: SID Filter Resonance (0..15)
    filterRes = value >> 3;
    updateSidFilter();
    setBotText("K2 Reso", filterRes);
  } else if (cc == 72 || cc == 3) {
    // K3: SID 12-bit Pulse Width (256..3840)
    pulseWidth = 256 + ((int)value * 28);
    for (int i = 0; i < 3; i++) {
      sidVoicePtr(i)->setPWLo((byte)(pulseWidth & 0xFF));
      sidVoicePtr(i)->setPWHi((byte)((pulseWidth >> 8) & 0x0F));
    }
    setBotText("K3 PWM", pulseWidth);
  } else if (cc == 73 || cc == 4) {
    // K4: SID Attack
    envA = value >> 3;
    for (int i = 0; i < 3; i++) sidVoicePtr(i)->setEnvelopeAttack(envA);
    setBotText("K4 Attack", envA);
  } else if (cc == 5 || cc == 75) {
    // K5 / K6: SID Decay / Sustain
    if (cc == 5) {
      envD = value >> 3;
      for (int i = 0; i < 3; i++) sidVoicePtr(i)->setEnvelopeDecay(envD);
      setBotText("K5 Decay", envD);
    } else {
      envS = value >> 3;
      for (int i = 0; i < 3; i++) sidVoicePtr(i)->setEnvelopeSustain(envS);
      setBotText("K6 Sustain", envS);
    }
  } else if (cc == 6) {
    envS = value >> 3;
    for (int i = 0; i < 3; i++) sidVoicePtr(i)->setEnvelopeSustain(envS);
    setBotText("K6 Sustain", envS);
  } else if (cc == 76 || cc == 7) {
    // K7: SID Release
    envR = value >> 3;
    for (int i = 0; i < 3; i++) sidVoicePtr(i)->setEnvelopeRelease(envR);
    setBotText("K7 Release", envR);
  } else if (cc == 77 || cc == 8) {
    // K8: YM2149 Sub/Chiptune Layer Mix (0..15) & Filter Mode cycling in upper quadrant
    ymLayerVol = value >> 3;
    for (int i = 0; i < 3; i++) {
      ymVoicePtr(i)->setTone(ymLayerVol > 0);
      if (voiceActive[i]) ymVoicePtr(i)->setVolume(ymLayerVol);
    }
    setBotText("K8 YM Mix", ymLayerVol);
  } else if (cc == 120 || cc == 123) {
    // All Notes Off / All Sound Off panic
    for (int i = 0; i < 3; i++) {
      voiceActive[i] = false;
      sidVoicePtr(i)->setGate(false);
      ymVoicePtr(i)->setVolume(0);
      ymVoicePtr(i)->setNote(128, 1);
    }
    updateLed();
    setBotText("AllNotesOff", 0);
  }
}

void onProgramChange(byte channel, byte program) {
  loadPatch(program % NUM_PATCHES);
  setBotText("ProgChange", currentPatch);
}

void onPitchBend(byte channel, int bend) {
  // bend is -8192..+8191 -> scale +/- ~2 semitones around each active voice's base note
  for (int i = 0; i < 3; i++) {
    if (voiceActive[i]) {
      int shifted = (int)voiceNote[i] + (octaveShift * 12);
      if (shifted < 12) shifted = 12;
      if (shifted > 108) shifted = 108;
      int baseSid = SID::MIDI2freq[shifted];
      int delta   = (baseSid * (bend >> 6)) >> 10; // ~ +/- 12% (+/- 2 semitones)
      int target  = baseSid + delta;
      if (target < 291) target = 291;
      if (target > 65535) target = 65535;
      sidVoicePtr(i)->setFreq(target);
    }
  }
}

void pollJoystick() {
  unsigned long now = millis();
  if (now - lastJoyPollMs < 140) return;

  if (digitalRead(PIN_JOY_RIGHT) == LOW) {
    lastJoyPollMs = now;
    loadPatch((currentPatch + 1) % NUM_PATCHES);
    setBotText("Joy Patch+", currentPatch);
  } else if (digitalRead(PIN_JOY_LEFT) == LOW) {
    lastJoyPollMs = now;
    loadPatch((currentPatch + NUM_PATCHES - 1) % NUM_PATCHES);
    setBotText("Joy Patch-", currentPatch);
  } else if (digitalRead(PIN_JOY_UP) == LOW) {
    lastJoyPollMs = now;
    if (octaveShift < 2) octaveShift++;
    setBotText("Octave Shift", octaveShift);
  } else if (digitalRead(PIN_JOY_DOWN) == LOW) {
    lastJoyPollMs = now;
    if (octaveShift > -2) octaveShift--;
    setBotText("Octave Shift", octaveShift);
  } else if (digitalRead(PIN_JOY_SELECT) == LOW) {
    lastJoyPollMs = now;
    if (!auditionGate) {
      auditionGate = true;
      onNoteOn(1, 48, 115);
      onNoteOn(1, 55, 110);
      onNoteOn(1, 60, 120);
      setBotText("Audition C5!", 60);
    }
  } else if (auditionGate) {
    auditionGate = false;
    onNoteOff(1, 48, 0);
    onNoteOff(1, 55, 0);
    onNoteOff(1, 60, 0);
  }
}

void setup() {
  pinMode(PIN_LED_GREEN, OUTPUT);
  digitalWrite(PIN_LED_GREEN, HIGH);

  // LCD contrast reference + 16x2 display init
  pinMode(PIN_LCD_CONTRAST, OUTPUT);
  digitalWrite(PIN_LCD_CONTRAST, LOW);
  lcd.begin(16, 2);
  lcd.clear();

  // 5-way joystick inputs
  pinMode(PIN_JOY_LEFT,   INPUT);
  pinMode(PIN_JOY_RIGHT,  INPUT);
  pinMode(PIN_JOY_UP,     INPUT);
  pinMode(PIN_JOY_DOWN,   INPUT);
  pinMode(PIN_JOY_SELECT, INPUT);

  // Initialize virtual YM2149 (Slot 13) & C64 SID 6581 (Slot 14)
  ym2149.setup(13);
  ym2149.reset();
  sid.setup(14);
  sid.reset();
  sid.setVolume(15);

  loadPatch(0);

  // Attach identical handlers to both 115200 USB-MIDI and 31250 5-Pin DIN MIDI
  usbMidi.setHandleNoteOn(onNoteOn);
  usbMidi.setHandleNoteOff(onNoteOff);
  usbMidi.setHandleControlChange(onControlChange);
  usbMidi.setHandleProgramChange(onProgramChange);
  usbMidi.setHandlePitchBend(onPitchBend);

  dinMidi.setHandleNoteOn(onNoteOn);
  dinMidi.setHandleNoteOff(onNoteOff);
  dinMidi.setHandleControlChange(onControlChange);
  dinMidi.setHandleProgramChange(onProgramChange);
  dinMidi.setHandlePitchBend(onPitchBend);

  usbMidi.begin(MIDI_CHANNEL_OMNI);
  usbMidi.turnThruOff(); // critical: do NOT echo raw MIDI bytes back to Pi 4 serial bridge!

  dinMidi.begin(MIDI_CHANNEL_OMNI);
  dinMidi.turnThruOff();

  digitalWrite(PIN_LED_GREEN, LOW);
}

void loop() {
  // Drain complete multi-byte packets from both MIDI UARTs on every pass
  while (usbMidi.read()) {}
  while (dinMidi.read()) {}

  // Expire YM2149 chiptune drum burst cleanly
  if (drumActive && (long)(millis() - drumEndMs) >= 0) {
    drumActive = false;
    ym2149.V3.setNoise(false);
    if (voiceActive[2] && ymLayerVol > 0) {
      ym2149.V3.setTone(true);
      int shifted = (int)voiceNote[2] + (octaveShift * 12) + ymOctaveOff;
      if (shifted < 12) shifted = 12;
      if (shifted > 115) shifted = 115;
      ym2149.V3.setNote(shifted, true);
      ym2149.V3.setVolume(ymLayerVol);
    } else {
      ym2149.V3.setVolume(0);
      ym2149.V3.setNote(128, 1);
    }
    updateLed();
  }

  pollJoystick();

  // Rate-limit LCD character writes (~15 Hz) so HD44780 delays never stall MIDI chords
  unsigned long now = millis();
  if ((lcdDirtyTop || lcdDirtyBot) && (now - lastLcdRefreshMs >= 65)) {
    lastLcdRefreshMs = now;
    if (lcdDirtyTop) {
      lcd.setCursor(0, 0);
      lcd.print(lcdTop);
      lcdDirtyTop = false;
    }
    if (lcdDirtyBot) {
      lcd.setCursor(0, 1);
      lcd.print(lcdBot);
      lcdDirtyBot = false;
    }
  }
}
