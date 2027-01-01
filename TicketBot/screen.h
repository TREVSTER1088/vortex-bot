// The kit's two-line LCD1602 (I2C: SDA 21, SCL 22): shows whether the bot is online. Needs the LiquidCrystal_I2C library.
// Runs as its own task, so it keeps telling the truth while the bot is busy, reconnecting or stuck.
// Works without a screen too: it looks for one every 2 seconds, so it can be plugged in later.
#pragma once
#include <Wire.h>
#include <LiquidCrystal_I2C.h>

volatile uint32_t loopSeen = 0;      // when loop() last ran
volatile bool screenUpdating = false;  // new firmware is coming in over USB
volatile uint8_t screenAddr = 0;     // 0 = no screen found (shown in STATUS)
volatile bool screenSwapped = false; // SDA and SCL are the other way round; works anyway

const char *screenState() {  // at most 16 characters
  static bool wasOnline = false;
  if (screenUpdating) return "Updating...";
  if (millis() - loopSeen > 120000) return "OFFLINE: frozen";
  if (WiFi.status() != WL_CONNECTED) return wasOnline || millis() > 30000 ? "OFFLINE: no WiFi" : "Connecting...";
  if (ready) { wasOnline = true; return "ONLINE"; }
  return wasOnline || millis() > 90000 ? "OFFLINE" : "Connecting...";
}

bool screenAt(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

uint8_t findScreen() {  // the backpack chip is at 0x20-0x27 or 0x38-0x3F
  for (uint8_t a = 0x27; a >= 0x20; a--) if (screenAt(a)) return a;
  for (uint8_t a = 0x3F; a >= 0x38; a--) if (screenAt(a)) return a;
  return 0;
}

void screenTask(void *) {
  LiquidCrystal_I2C *lcd = nullptr;
  String shown;
  Wire.begin(21, 22);
  Wire.setTimeOut(20);
  for (;;) {
    if (screenAddr && !screenAt(screenAddr)) screenAddr = 0;  // unplugged
    if (!screenAddr) {
      uint8_t a = findScreen();
      if (!a) {  // try the two wires the other way round next time
        Wire.end();
        screenSwapped = !screenSwapped;
        Wire.begin(screenSwapped ? 22 : 21, screenSwapped ? 21 : 22);
        Wire.setTimeOut(20);
      } else {
        delete lcd;
        lcd = new LiquidCrystal_I2C(a, 16, 2);
        lcd->init();
        lcd->backlight();
        shown = "";
        screenAddr = a;
      }
    }
    if (screenAddr) {
      String now = screenState();
      if (now != shown) {
        lcd->setCursor(0, 0);
        lcd->print("Vortex Bot      ");
        lcd->setCursor(0, 1);
        lcd->printf("%-16s", now.c_str());
        shown = now;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(screenAddr ? 1000 : 2000));
  }
}

void startScreen() {
  loopSeen = millis();
  xTaskCreatePinnedToCore(screenTask, "screen", 3584, nullptr, 1, nullptr, 0);
}