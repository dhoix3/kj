#pragma once
#include "Arduino.h"
#include <stdint.h>
#define TFT_BLACK 0x000000
#define TFT_WHITE 0xFFFFFF
#define TFT_GRAY 0x808080
#define TFT_GREEN 0x00FF00
#define TFT_RED   0xFF0000
#define TFT_CYAN  0x00FFFF
#define TFT_YELLOW 0xFFFF00
struct LGFX_Palette { void setTextColor(int) {} void setTextPalette(int) {} };
class LGFX_Device {
public:
  int width() { return 135; }
  int height() { return 240; }
  void setRotation(int) {}
  void setBrightness(uint8_t) {}
  void setTextSize(uint8_t) {}
  void setTextWrap(bool) {}
  void setFont(const void*) {}
  void setTextColor(int, int = TFT_WHITE) {}
  void setCursor(int, int) {}
  void setScrollArea(int, int, int) {}
  void fillScreen(int) {}
  void fillRect(int, int, int, int, int) {}
  void drawPixel(int, int, int) {}
  void drawRect(int, int, int, int, int) {}
  void fillCircle(int, int, int, int) {}
  void drawLine(int, int, int, int, int) {}
  void drawLine(float, float, float, float, int) {}
  int g_textWidth10 = 60;  // фейд: ширина "MMMMMMMMMM"
  int textWidth(const char*) { return g_textWidth10; }
  int drawString(const char*, int, int) { return 48; }
  int drawNumber(long, int, int) { return 32; }
  int drawCentreString(const char*, int, int) { return 48; }
  int drawCenterString(const char*, int, int) { return 48; }
  int printf(const char*, ...) { return 0; }
  int print(const char*) { return 6*8; }
  int print(const String&) { return 6*8; }
  int println(const char*) { return 6*8; }
  int println() { return 6*8; }
  void display() {}
  LGFX_Palette& getPalette() { static LGFX_Palette p; return p; }
};
class LGFX_Sprite { public: void setRotation(int) {} void createSprite(int,int){} };
class __LGFX_PALETTE_BUILTIN {};
