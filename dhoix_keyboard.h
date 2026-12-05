// ============================================================================
//  dhoix_keyboard.h — экранная клавиатура DHOIX STUDY.
//  Поддерживает RU/EN/цифры-символы слои. Ввод: буквы, цифры, пробел,
//  backspace, очистка, смена слоя, отправка, назад. 3-кнопочный контроль
//  (A=следующий ключ, B=предыдущий, C=подтверждение).
//  Сохраняет введённый текст при переходах. Правильная UTF-8-обрезка.
//  Кириллические буквы хранятся как UTF-8-байты (2 байта на букву).
// ============================================================================
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include <cstring>

// Слои клавиатуры.
enum DhoixKbLayout {
  KB_RU = 0,
  KB_EN = 1,
  KB_DIGIT = 2,
  KB_LAYOUT_COUNT = 3,
};

// Код действия ключа.
enum DhoixKbAction {
  KB_ACT_CHAR = 0,      // ввести символ
  KB_ACT_SPACE,         // пробел
  KB_ACT_BACKSPACE,     // удалить один символ
  KB_ACT_CLEAR,         // очистить всё
  KB_ACT_LAYOUT,        // сменить слой
  KB_ACT_SEND,          // отправить вопрос
  KB_ACT_BACK,          // назад
  KB_ACT_PAGE,          // следующая страница ключей
};

// Одна клавиша. ch — UTF-8-байты символа (для KB_ACT_CHAR). chLen — длина в байтах.
struct DhoixKey {
  char label[8];
  DhoixKbAction action;
  char ch[4];            // UTF-8-байты для KB_ACT_CHAR
  uint8_t chLen;         // длина ch в байтах (0 для функциональных ключей)
};

// Максимальная длина вопроса (в символах-кодовых точках).
#define DHOIX_KB_MAX_CHARS 120

// Состояние клавиатуры.
struct DhoixKbState {
  String text;
  DhoixKbLayout layout;
  int cursor;            // позиция курсора (в кодовых точках)
  int keyCursor;         // индекс выбранной клавиши на экране
  int page;              // страница ключей
  bool active;           // клавиатура активна (отображается)
  bool sendRequested;    // запрос отправки (для выхода)
  bool backRequested;    // запрос назад
};

// Предварительное объявление (используется в dhoix_kb_press_key).
static inline bool dhoix_kb_text_ready(const DhoixKbState& kb);

// Функции UTF-8.
static inline size_t kb_utf8_char_len(uint8_t c) {
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  return 4;
}

// Подсчёт количества кодовых точек в строке.
static inline size_t kb_char_count(const String& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.length(); ) {
    size_t len = kb_utf8_char_len((uint8_t)s[i]);
    if (i + len > s.length()) len = 1;
    i += len;
    n++;
  }
  return n;
}

// Найти позицию в байтах для charIndex-ной кодовой точки.
static inline size_t kb_byte_pos(const String& s, size_t charIndex) {
  size_t i = 0;
  size_t n = 0;
  while (i < s.length() && n < charIndex) {
    size_t len = kb_utf8_char_len((uint8_t)s[i]);
    if (i + len > s.length()) len = 1;
    i += len;
    n++;
  }
  return i;
}

// RU буквы как UTF-8-байты. Кодовые точки: А=0x0410, Б=0x0411, ... Я=0x042F, ё=0x0451.
// UTF-8: 0xC0 | (cp >> 6), 0x80 | (cp & 0x3F).
static const char DHOIX_KB_RU_UTF8[][3] = {
  "\xD0\x90", "\xD0\x91", "\xD0\x92", "\xD0\x93", "\xD0\x94", "\xD0\x95", "\xD0\x96",
  "\xD0\x97", "\xD0\x98", "\xD0\x99", "\xD0\x9A", "\xD0\x9B", "\xD0\x9C", "\xD0\x9D",
  "\xD0\x9E", "\xD0\x9F", "\xD0\xA0", "\xD0\xA1", "\xD0\xA2", "\xD0\xA3", "\xD0\xA4",
  "\xD0\xA5", "\xD0\xA6", "\xD0\xA7", "\xD0\xA8", "\xD0\xA9", "\xD0\xAA", "\xD0\xAB",
  "\xD0\xAC", "\xD0\xAD", "\xD0\xAE", "\xD0\xAF",
  "\xD1\x91",  // ё
};
#define DHOIX_KB_RU_COUNT 33

// EN буквы (ASCII).
static const char DHOIX_KB_EN_UTF8[] =
  "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
#define DHOIX_KB_EN_COUNT 26

// Цифры и символы (ASCII).
static const char DHOIX_KB_DIGIT_UTF8[] =
  "0123456789+-*/.,()%=";
#define DHOIX_KB_DIGIT_COUNT 20

// Функциональные клавиши (постоянно доступны).
static const DhoixKey DHOIX_KB_FUNCTIONS[] = {
  {"SPACE", KB_ACT_SPACE, {0}, 0},
  {"DEL", KB_ACT_BACKSPACE, {0}, 0},
  {"CLR", KB_ACT_CLEAR, {0}, 0},
  {"LAY", KB_ACT_LAYOUT, {0}, 0},
  {"SEND", KB_ACT_SEND, {0}, 0},
  {"BACK", KB_ACT_BACK, {0}, 0},
};
#define DHOIX_KB_FUNCTION_COUNT 6

// Максимальное количество ключей на одной странице.
#define DHOIX_KB_KEYS_PER_PAGE 12

// Сборка списка ключей для слоя (символы + функции).
static inline std::vector<DhoixKey> dhoix_kb_build_keys(DhoixKbLayout layout) {
  std::vector<DhoixKey> keys;
  DhoixKey k;
  memset(&k, 0, sizeof(k));
  if (layout == KB_RU) {
    for (int i = 0; i < DHOIX_KB_RU_COUNT; i++) {
      memset(&k, 0, sizeof(k));
      k.action = KB_ACT_CHAR;
      k.chLen = 2;
      k.ch[0] = DHOIX_KB_RU_UTF8[i][0];
      k.ch[1] = DHOIX_KB_RU_UTF8[i][1];
      k.label[0] = 'A' + (i % 26); k.label[1] = '\0';  // техническая метка
      keys.push_back(k);
    }
  } else if (layout == KB_EN) {
    for (int i = 0; i < DHOIX_KB_EN_COUNT; i++) {
      memset(&k, 0, sizeof(k));
      k.action = KB_ACT_CHAR;
      k.chLen = 1;
      k.ch[0] = DHOIX_KB_EN_UTF8[i];
      k.label[0] = DHOIX_KB_EN_UTF8[i]; k.label[1] = '\0';
      keys.push_back(k);
    }
  } else {
    for (int i = 0; i < DHOIX_KB_DIGIT_COUNT; i++) {
      memset(&k, 0, sizeof(k));
      k.action = KB_ACT_CHAR;
      k.chLen = 1;
      k.ch[0] = DHOIX_KB_DIGIT_UTF8[i];
      k.label[0] = DHOIX_KB_DIGIT_UTF8[i]; k.label[1] = '\0';
      keys.push_back(k);
    }
  }
  for (int i = 0; i < DHOIX_KB_FUNCTION_COUNT; i++) {
    keys.push_back(DHOIX_KB_FUNCTIONS[i]);
  }
  return keys;
}

// Инициализация состояния.
static inline void dhoix_kb_init(DhoixKbState& kb) {
  kb.text = "";
  kb.layout = KB_RU;
  kb.cursor = 0;
  kb.keyCursor = 0;
  kb.page = 0;
  kb.active = false;
  kb.sendRequested = false;
  kb.backRequested = false;
}

// Смена слоя.
static inline void dhoix_kb_next_layout(DhoixKbState& kb) {
  kb.layout = (DhoixKbLayout)((kb.layout + 1) % KB_LAYOUT_COUNT);
  kb.page = 0;
  kb.keyCursor = 0;
}

// Вставка символа в курсор. ch — UTF-8-байты, chLen — их количество.
static inline void dhoix_kb_insert_char(DhoixKbState& kb, const char* ch, size_t chLen) {
  size_t curCount = kb_char_count(kb.text);
  if (curCount >= DHOIX_KB_MAX_CHARS) return;
  size_t bytePos = kb_byte_pos(kb.text, (size_t)kb.cursor);
  String sc = "";
  for (size_t i = 0; i < chLen && i < 4; i++) sc += ch[i];
  kb.text = kb.text.substring(0, bytePos) + sc + kb.text.substring(bytePos);
  kb.cursor++;
}

// Удаление символа перед курсором.
static inline void dhoix_kb_backspace(DhoixKbState& kb) {
  if (kb.cursor <= 0) return;
  size_t target = (size_t)kb.cursor - 1;
  size_t bytePos = kb_byte_pos(kb.text, target);
  if (bytePos >= kb.text.length()) return;
  size_t len = kb_utf8_char_len((uint8_t)kb.text[bytePos]);
  if (bytePos + len > kb.text.length()) len = 1;
  kb.text = kb.text.substring(0, bytePos) + kb.text.substring(bytePos + len);
  kb.cursor--;
}

// Очистка.
static inline void dhoix_kb_clear(DhoixKbState& kb) {
  kb.text = "";
  kb.cursor = 0;
}

// Обработка нажатия клавиши.
// Вернёт true, если действие завершает клавиатуру (отправка или назад).
static inline bool dhoix_kb_press_key(DhoixKbState& kb, const DhoixKey& key) {
  switch (key.action) {
    case KB_ACT_CHAR:
      dhoix_kb_insert_char(kb, key.ch, key.chLen);
      return false;
    case KB_ACT_SPACE:
      dhoix_kb_insert_char(kb, " ", 1);
      return false;
    case KB_ACT_BACKSPACE:
      dhoix_kb_backspace(kb);
      return false;
    case KB_ACT_CLEAR:
      dhoix_kb_clear(kb);
      return false;
    case KB_ACT_LAYOUT:
      dhoix_kb_next_layout(kb);
      return false;
    case KB_ACT_SEND:
      if (dhoix_kb_text_ready(kb)) {
        kb.sendRequested = true;
        return true;
      }
      return false;
    case KB_ACT_BACK:
      kb.backRequested = true;
      kb.active = false;
      return true;
    case KB_ACT_PAGE:
      return false;
  }
  return false;
}

// Клавиши текущей страницы.
static inline std::vector<DhoixKey> dhoix_kb_page_keys(DhoixKbState& kb) {
  std::vector<DhoixKey> all = dhoix_kb_build_keys(kb.layout);
  std::vector<DhoixKey> page;
  size_t start = (size_t)kb.page * DHOIX_KB_KEYS_PER_PAGE;
  for (size_t i = start; i < all.size() && i < start + DHOIX_KB_KEYS_PER_PAGE; i++) {
    page.push_back(all[i]);
  }
  return page;
}

// Следующая клавиша (A = вперёд).
static inline void dhoix_kb_key_next(DhoixKbState& kb) {
  std::vector<DhoixKey> page = dhoix_kb_page_keys(kb);
  if (page.empty()) return;
  kb.keyCursor++;
  if (kb.keyCursor >= (int)page.size()) {
    std::vector<DhoixKey> all = dhoix_kb_build_keys(kb.layout);
    size_t nextStart = (size_t)(kb.page + 1) * DHOIX_KB_KEYS_PER_PAGE;
    if (nextStart >= all.size()) {
      kb.keyCursor = (int)page.size() - 1;
    } else {
      kb.page++;
      kb.keyCursor = 0;
    }
  }
}

// Предыдущая клавиша (B = назад).
static inline void dhoix_kb_key_prev(DhoixKbState& kb) {
  std::vector<DhoixKey> page = dhoix_kb_page_keys(kb);
  if (page.empty()) return;
  kb.keyCursor--;
  if (kb.keyCursor < 0) {
    if (kb.page > 0) {
      kb.page--;
      kb.keyCursor = DHOIX_KB_KEYS_PER_PAGE - 1;
      std::vector<DhoixKey> prevPage = dhoix_kb_page_keys(kb);
      if (kb.keyCursor >= (int)prevPage.size()) {
        kb.keyCursor = (int)prevPage.size() - 1;
      }
    } else {
      kb.keyCursor = 0;
    }
  }
}

// Клавиша по курсору.
static inline DhoixKey dhoix_kb_current_key(DhoixKbState& kb) {
  std::vector<DhoixKey> page = dhoix_kb_page_keys(kb);
  if (kb.keyCursor < 0 || kb.keyCursor >= (int)page.size()) {
    DhoixKey empty; memset(&empty, 0, sizeof(empty));
    empty.action = KB_ACT_BACK;
    return empty;
  }
  return page[kb.keyCursor];
}

// Проверка готовности текста для отправки.
static inline bool dhoix_kb_text_ready(const DhoixKbState& kb) {
  return kb.text.length() > 0;
}
