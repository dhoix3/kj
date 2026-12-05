// ============================================================================
//  dhoix_font_render.h — рендерер кастомного 5x7 Cyrillic шрифта для DHOIX STUDY.
//  Рисует glyph через M5GFX.drawPixel (прямое письмо пикселей). Шрифт из
//  dhoix_font.h хранится в Flash (PROGMEM). Никакого PSRAM, никаких внешних
//  файлов шрифтов.
// ============================================================================
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "dhoix_font.h"

#ifndef TFT_BLACK
#define TFT_BLACK 0x000000
#endif
#ifndef TFT_WHITE
#define TFT_WHITE 0xFFFFFF
#endif
#ifndef TFT_GRAY
#define TFT_GRAY 0x808080
#endif
#ifndef TFT_GREEN
#define TFT_GREEN 0x00FF00
#endif
#ifndef TFT_RED
#define TFT_RED 0xFF0000
#endif
#ifndef TFT_YELLOW
#define TFT_YELLOW 0xFFFF00
#endif
#ifndef TFT_CYAN
#define TFT_CYAN 0x00FFFF
#endif

// Декодирует UTF-8 кодовую точку, начиная с байта c.
// Вернёт длину в байтах и приметает cp через выходной параметр.
static inline size_t dhoix_utf8_decode(uint8_t c, uint32_t& cp) {
  if (c < 0x80) { cp = c; return 1; }
  if ((c & 0xE0) == 0xC0) { cp = ((uint32_t)(c & 0x1F) << 6); return 2; }
  if ((c & 0xF0) == 0xE0) { cp = ((uint32_t)(c & 0x0F) << 12); return 3; }
  cp = ((uint32_t)(c & 0x07) << 18); return 4;
}

// Полностью декодирует UTF-8 кодовую точку, начиная с позиции i в s.
// Вернёт длину в байтах (1..4). Защита от обрезанного символа — 1 байт.
static inline size_t dhoix_utf8_char_len(const char* s, size_t i, size_t maxLen) {
  uint8_t c = (uint8_t)s[i];
  size_t len = 1;
  if (c < 0x80) len = 1;
  else if ((c & 0xE0) == 0xC0) len = 2;
  else if ((c & 0xF0) == 0xE0) len = 3;
  else len = 4;
  if (i + len > maxLen) len = 1;
  return len;
}

// Рисует один glyph на дисплее. x0, y0 — позиция верхнего левого угла glyph.
// data — 7 байт (по одному на строку). Каждый байт: 5 бит (столбцы),
// MSB = левый столбец (согласно генератору: ".#..." → 1<<(4-1)=8=0b01000,
// bit3 = 2-й столбец, bit4 = 1-й столбец слева).
static inline void dhoix_draw_glyph(LGFX_Device& disp, int32_t x0, int32_t y0,
                                    const uint8_t* glyph, int32_t color) {
  if (!glyph) return;
  for (int row = 0; row < DHOIX_GLYPH_H; row++) {
    uint8_t line = pgm_read_byte(&glyph[row]);
    for (int bit = 0; bit < DHOIX_GLYPH_W; bit++) {
      // bit i (столбец слева направо, 0..4) = бит (4 - i) в byte.
      // MSB (bit 4) = левый столбец (col 0).
      if ((line >> (DHOIX_GLYPH_W - 1 - bit)) & 1) {
        disp.drawPixel(x0 + bit, y0 + row, color);
      }
    }
  }
}

// Вернёт ширину строки в пикселях (моноширинный шрифт).
static inline int32_t dhoix_text_width_str(const char* s) {
  if (!s) return 0;
  int32_t n = 0;
  for (size_t i = 0; s[i] != '\0'; ) {
    i += dhoix_utf8_char_len(s, i, strlen(s));
    n += DHOIX_GLYPH_ADVANCE;
  }
  return n;
}

// Рисует строку (одну линию) начиная с (x, y). Возврат — ширина в пикселях.
// Не делает перенос — это ответственность вызывающего. Незнакомые символы
// рисуются как пробел.
static inline int32_t dhoix_draw_string(LGFX_Device& disp, int32_t x, int32_t y,
                                        const char* s, int32_t color) {
  int32_t cx = x;
  if (!s) return 0;
  size_t len = strlen(s);
  for (size_t i = 0; i < len; ) {
    size_t cl = dhoix_utf8_char_len(s, i, len);
    uint8_t c = (uint8_t)s[i];
    uint32_t cp = c;
    if (cl == 2) cp = ((uint32_t)(c & 0x1F) << 6) | ((uint32_t)(uint8_t)s[i + 1] & 0x3F);
    else if (cl == 3) cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(uint8_t)s[i + 1] & 0x3F) << 6 | ((uint32_t)(uint8_t)s[i + 2] & 0x3F);
    else if (cl == 4) cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(uint8_t)s[i + 1] & 0x3F) << 12 | ((uint32_t)(uint8_t)s[i + 2] & 0x3F) << 6 | ((uint32_t)(uint8_t)s[i + 3] & 0x3F);
    const uint8_t* g = dhoix_font_glyph(cp);
    if (g) dhoix_draw_glyph(disp, cx, y, g, color);
    // Незнакомый символ — оставляем пробел (advance без рисования).
    cx += DHOIX_GLYPH_ADVANCE;
    i += cl;
  }
  return cx - x;
}

// Рисует строку (Arduino String).
static inline int32_t dhoix_draw_string(LGFX_Device& disp, int32_t x, int32_t y,
                                        const String& s, int32_t color) {
  return dhoix_draw_string(disp, x, y, s.c_str(), color);
}

// Разбивает текст на строки, каждая не шире maxWidth пикселей.
// Перенос по пробелам (как wrapText в скетче). Возвращает линии.
static inline std::vector<String> dhoix_wrap(const String& text, int32_t maxWidth) {
  std::vector<String> lines;
  int maxChars = maxWidth / DHOIX_GLYPH_ADVANCE;
  if (maxChars <= 0) maxChars = 1;
  size_t len = text.length();
  size_t i = 0;
  String cur;
  int curLen = 0;
  while (i < len) {
    size_t cl = dhoix_utf8_char_len(text.c_str(), i, len);
    uint8_t c = (uint8_t)text[i];
    if (c == '\n') {
      lines.push_back(cur);
      cur = "";
      curLen = 0;
      i += cl;
      continue;
    }
    cur += text.substring(i, i + cl);
    curLen++;
    i += cl;
    if (curLen >= maxChars) {
      int sp = cur.lastIndexOf(' ');
      if (sp > 0 && (size_t)(sp + 1) < cur.length()) {
        lines.push_back(cur.substring(0, (size_t)sp));
        cur = cur.substring((size_t)(sp + 1));
        curLen = 1;
      } else {
        lines.push_back(cur);
        cur = "";
        curLen = 0;
      }
    }
  }
  if (!cur.isEmpty()) lines.push_back(cur);
  return lines;
}
