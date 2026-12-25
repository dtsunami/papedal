#include <Arduino.h>
#include <LiquidCrystal.h>
#include <YM2149.h>
#include <SID.h>

// Exact RetroCade MegaWing Pin Mapping from RetroCade.h:
// 16x2 Character LCD: RS=WING_B_10(26), RW=WING_B_9(25), E=WING_B_8(24), DB4..7=WING_B_7..4(23..20)
LiquidCrystal lcd(WING_B_10, WING_B_9, WING_B_8, WING_B_7, WING_B_6, WING_B_5, WING_B_4);

// Virtual Arcade & C64 Sound Chips inside the Spartan-6 LX9 FPGA:
//   Slot 13 = Yamaha YM2149, Slot 14 = Commodore 64 MOS 6581 SID
YM2149 ym2149;
SID    sid;

// 5-Way Mini-Joystick Pins (Active-LOW on RetroCade MegaWing)
const int PIN_JOY_LEFT     = WING_B_11; // 27
const int PIN_JOY_RIGHT    = WING_B_12; // 28
const int PIN_JOY_UP       = WING_B_13; // 29
const int PIN_JOY_DOWN     = WING_B_14; // 30
const int PIN_JOY_SELECT   = WING_B_15; // 31
const int PIN_LCD_CONTRAST = WING_C_14; // 46

unsigned long lastTick = 0;
unsigned int secondsUp = 0;
bool notePlaying = false;

void playNote(int midiNote, const char* label, bool useSid) {
  if (useSid) {
    ym2149.V1.setNote(128, 1); // 128 = silence on YM2149
    sid.V1.setNote(midiNote, 1);
  } else {
    sid.V1.setNote(midiNote, 0);
    ym2149.V1.setVolume(13);
    ym2149.V1.setNote(midiNote, 1);
  }
  notePlaying = true;

  lcd.setCursor(0, 1);
  lcd.print(label);
  lcd.print("        ");

  Serial.print("Joystick -> ");
  Serial.println(label);
}

void stopNotes() {
  if (notePlaying) {
    ym2149.V1.setNote(128, 1); // 128 = 0 Hz (off) in YM2149 table
    sid.V1.setNote(0, 0);      // gate off on SID
    notePlaying = false;
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println("RetroCade ZPUino 2.0 + VS Code CLI Starter Ready!");

  // Set LCD contrast reference & initialize 16x2 LCD
  pinMode(PIN_LCD_CONTRAST, OUTPUT);
  digitalWrite(PIN_LCD_CONTRAST, LOW);
  lcd.begin(16, 2);
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("RetroCade Ready!");
  lcd.setCursor(0, 1);
  lcd.print("Move Joystick...");

  // Configure 5-way joystick inputs
  pinMode(PIN_JOY_LEFT,   INPUT);
  pinMode(PIN_JOY_RIGHT,  INPUT);
  pinMode(PIN_JOY_UP,     INPUT);
  pinMode(PIN_JOY_DOWN,   INPUT);
  pinMode(PIN_JOY_SELECT, INPUT);

  // Initialize virtual YM2149 (slot 13) & C64 SID (slot 14)
  ym2149.setup(13);
  ym2149.reset();
  ym2149.V1.setTone(true);
  ym2149.V1.setVolume(13);

  sid.setup(14);
  sid.reset();
  sid.setVolume(15);
  sid.V1.setInstrument("Calliope", 0, 0, 15, 0, 0, 0, 0, 1, 0);
}

void loop() {
  // Active-LOW joystick soundboard (YM2149 on directions, C64 SID on Select push!)
  if (digitalRead(PIN_JOY_UP) == LOW) {
    playNote(72, "YM: UP (C5)", false);
    delay(60);
  } else if (digitalRead(PIN_JOY_DOWN) == LOW) {
    playNote(60, "YM: DOWN (C4)", false);
    delay(60);
  } else if (digitalRead(PIN_JOY_LEFT) == LOW) {
    playNote(64, "YM: LEFT (E4)", false);
    delay(60);
  } else if (digitalRead(PIN_JOY_RIGHT) == LOW) {
    playNote(67, "YM: RIGHT (G4)", false);
    delay(60);
  } else if (digitalRead(PIN_JOY_SELECT) == LOW) {
    playNote(60, "SID: C64 BASS!", true);
    delay(60);
  } else {
    stopNotes();
  }

  // Live uptime counter in top-right corner of LCD
  if (millis() - lastTick >= 1000) {
    lastTick = millis();
    secondsUp++;
    lcd.setCursor(12, 0);
    lcd.print("    ");
    lcd.setCursor(12, 0);
    lcd.print(secondsUp);
  }
}