/* ============================================================================
 *  DHOIX STUDY — карманный помощник для 7-го класса (M5StickC Plus2 K016-P2)
 *  На основе голосового AI-ассистента Zexkora. Развитие существующего проекта.
 *
 *  Функции:
 *    - Шпаргалки (Математика, Физика, Русский, Английский, История, География)
 *    - DeepSeek AI (текстовый ввод с экранной клавиатуры через Zexkora Gateway)
 *    - Калькулятор (+ - * /, скобки, процент, отрицательные, десятичные)
 *    - Тесты (оффлайн, по предметам)
 *    - История диалога (просмотр, прокрутка, очистка)
 *    - Настройки
 *
 *  Ввод AI — ТОЛЬКО текст с экранной клавиатуры. Микрофон для ввода AI
 *  НЕ используется. Функции записи/STT сохранены (processUtterance,
 *  transcribeAudio, recordAudio) но в обычной работе DHOIX STUDY не вызываются.
 *
 *  Hardware: ESP32-PICO-V3-02 (2 МБ PSRAM), ST7789v2 135x240, микрофон SPM1423,
 *  кнопки A (GPIO37), B (GPIO39), C (GPIO35, BtnPWR). M5Unified 0.3.1,
 *  M5GFX 0.3.1, ArduinoJson 7.x, Arduino-ESP32 core 3.3.x.
 *  Кнопки A/B читаются напрямую через GPIO (M5Unified для Plus2 не отображает
 *  их через API кнопок). Кнопка C — через M5.BtnPWR.
 *  Кириллица рендерится кастомным 5x7 bitmap шрифтом (dhoix_font.h, Flash).
 *
 *  HTTPClient: begin(client, url) + POST(payload, size). POST() возвращает
 *  HTTP-код: >0 — статус, <0 — ошибка сети.
 * ============================================================================ */
#include <M5Unified.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <vector>
#include <string>
#include <cmath>
#include <cstring>
#include <new>
#include <atomic>
#include <thread>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>

// --- Konfiguration (Secrets — локальный файл, НЕ в Git) ---
#include "secrets.h"

// --- DHOIX STUDY модули ---
#include "dhoix_font.h"
#include "dhoix_font_render.h"
#include "dhoix_cheatsheets.h"
#include "dhoix_calculator.h"
#include "dhoix_tests.h"
#include "dhoix_keyboard.h"
#include "dhoix_buttons.h"

// ========================= КОНФИГУРАЦИЯ =========================
// Значения из secrets.h (WIFI_SSID, WIFI_PASSWORD, ZEXKORA_API_KEY, ...)
// TLS_CA_CERT — String (тесты меняют значение напрямую).
String TLS_CA_CERT = TLS_CA_CERT_INIT;

// --- Параметры сети / энергосбережения ---
constexpr uint32_t SAMPLE_RATE = 16000;
constexpr size_t   REC_BLOCK_BYTES = 1024;
constexpr uint32_t MAX_RECORD_SECONDS = 10;
constexpr uint32_t REC_FINISH_TIMEOUT_MS = 5000;
constexpr uint32_t HTTP_TIMEOUT_MS = 60000;
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000;
constexpr uint32_t WIFI_RETRY_MS = 30000;
constexpr uint32_t IDLE_SLEEP_MS = 60000;
constexpr uint32_t BTN_LONGPRESS_MS = 800;
constexpr uint32_t RETRY_DELAY_MS = 1200;
constexpr uint32_t REC_STALL_MS = 3000;
constexpr uint32_t MIC_MIN_BYTES = SAMPLE_RATE * sizeof(int16_t) / 4;

// Разметка экрана
constexpr int HEADER_H = 14, STATUS_Y = 16, BAR_Y = 22, BAR_H = 6;
constexpr int LINE_HEIGHT = 13, MARGIN_X = 0;
constexpr size_t CHARS_PER_LINE = 22;
constexpr uint8_t HIST_MAX = 10;
constexpr size_t HIST_MSG_MAX = 500;
constexpr size_t JSON_BUF_MAX = 4096;
static const char BOUNDARY[] = "----M5StickCPlus2Boundary";

// --- System prompt пресетов (русский) ---
// Режимы ответа DeepSeek. g_aiMode индексирует этот массив.
static const char* const AI_MODE_PROMPTS[] = {
  // 0: Кратко
  "Ты помощник для ученика 7 класса. Отвечаешь Кратко и по делу — 2-3 предложения, без лишних деталей.",
  // 1: Подробно
  "Ты помощник для ученика 7 класса. Отвечаешь Подробно: давай объяснение, примеры, структуру ответа.",
  // 2: Объясни как ученику 7 класса
  "Ты учитель для ученика 7 класса. Объясняешь просто, на понятных примерах из жизни, без сложных терминов.",
  // 3: Реши задачу пошагово
  "Ты помощник по математике для 7 класса. Решаешь задачи Пошагово: каждый шаг — отдельная строка, с пояснением.",
  // 4: Объясни формулу
  "Ты помощник по физике и математике для 7 класса. Объясняешь Формулы: что означает каждая буква, единицы измерения, пример расчёта.",
  // 5: Проверь моё решение
  "Ты помощник для ученика 7 класса. Проверяешь Решение: указываешь ошибки, объясняешь, как сделать правильно.",
};
#define AI_MODE_COUNT 6

// Состояния и глобальные переменные
enum AppState { ST_IDLE, ST_RECORDING, ST_SENDING, ST_SLEEP };
AppState g_state = ST_IDLE;
String   g_status, g_response, g_lastError;
std::vector<String> g_lines;
size_t   g_scroll = 0;
uint32_t g_lastActivity = 0;
bool     g_recording = false;
bool     g_tlsError = false;
int      g_lastHttpCode = -1;

struct Msg { String role; String content; };
std::vector<Msg> g_history;

// --- DHOIX STUDY: состояние экрана и AI ---
enum DhoixScreen {
  SC_MENU = 0,
  SC_CHEAT_LIST,
  SC_CHEAT_VIEW,
  SC_AI_MODE,
  SC_AI_KB,
  SC_AI_RESULT,
  SC_CALC,
  SC_TEST_LIST,
  SC_TEST_Q,
  SC_TEST_RESULT,
  SC_HISTORY,
  SC_SETTINGS,
};
static DhoixScreen g_screen = SC_MENU;
int g_menuSel = 0;       // выбор в меню (0..5)
int g_aiMode = 0;        // режим ответа (0..5)
static int g_cheatSubject = 0;  // предмет шпаргалок
static int g_cheatTopic = 0;    // тема в шпаргалке
static int g_testSubject = 0;   // предмет тестов
static int g_testTopic = 0;     // тема в тесте
static int g_testQ = 0;         // вопрос в тесте
static int g_testSel = 0;       // выбранный вариант ответа
static int g_testScore = 0;     // счётчик правильных
static int g_testTotal = 0;     // всего вопросов
static int g_testDone = 0;      // завершено вопросов
bool g_calcDone = false; // калькулятор: показать результат
static dhoix_calc::CalcResult g_calcResult; // результат калькулятора
static DhoixKbState g_kb;       // состояние клавиатуры
static DhoixButtonState g_btn;  // состояние кнопок

// --- AI запрос (неблокирующий): отдельный поток ---
struct AiRequestState {
  std::atomic<bool> inProgress{false};   // атомарный: пишет worker, читает main
  std::atomic<bool> done{false};         // атомарный: пишет worker, читает main
  String question;
  String answer;
  String error;
  int mode = 0;
};
static AiRequestState g_aiReq;
static std::thread g_aiThread;

// Аллокатор PSRAM (сохранён из оригинала)
struct PsramAllocator {
  using value_type = uint8_t;
  PsramAllocator() = default;
  PsramAllocator(const PsramAllocator&) = default;
  template <class U> struct rebind { using other = PsramAllocator; };
  static bool psramOk() {
    void* probe = heap_caps_malloc(32, MALLOC_CAP_SPIRAM);
    bool ok = (probe != nullptr) && esp_ptr_external_ram(probe);
    heap_caps_free(probe);
    return ok;
  }
  uint8_t* allocate(size_t n) {
    uint8_t* p = psramOk() ? (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM)
                           : (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_8BIT);
    if (!p) p = (uint8_t*)malloc(n);
    if (!p) throw std::bad_alloc();
    return p;
  }
  void deallocate(uint8_t* p, size_t) { free(p); }
};
using PsramVector = std::vector<uint8_t, PsramAllocator>;

// Запись микрофона: 2-слотный стейк-коин + callback
PsramVector* g_recOut = nullptr;
PsramVector* g_recStage = nullptr;
size_t     g_recMax = 0;
std::atomic<uint32_t> g_recReady{0};
std::atomic<uint8_t>   g_recStageFree{0b11};

// ========================= Wi-Fi =========================
bool connectWiFi() {
  WiFi.mode(WIFI_STA); WiFi.disconnect(false); delay(100);
  Serial.printf("[WiFi] Подключение к сети «%s»...\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t start = millis();
  while (millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
    if (WiFi.isConnected()) {
      Serial.printf("[WiFi] Подключено. IP: %s\n", WiFi.localIP().toString().c_str());
      return true;
    }
    delay(200);
  }
  Serial.println("[WiFi] Ошибка: не удалось подключиться");
  return false;
}

// ========================= UI: заголовок, индикаторы, экран =========================
int32_t g_dispW = 135, g_dispH = 240;
void syncDisplaySize() { g_dispW = M5.Display.width(); g_dispH = M5.Display.height(); }

size_t computeCharsPerLine() {
  int32_t w = g_dispW;
  if (w <= 0) return CHARS_PER_LINE;
  M5.Display.setTextSize(1);
  int w10 = M5.Display.textWidth("MMMMMMMMMM");
  if (w10 <= 0) return CHARS_PER_LINE;
  int cw = w10 / 10;
  if (cw <= 0) return CHARS_PER_LINE;
  size_t n = (size_t)((w - (int32_t)MARGIN_X * 2) / cw);
  if (n < 8) n = 8;
  if (n > 64) n = 64;
  return n;
}

void drawHeader() {
  M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(0, 2); M5.Display.print("DHOIX STUDY");
  int32_t w = g_dispW;
  if (WiFi.isConnected()) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.setCursor(w - 26, 2); M5.Display.print("WiFi");
  } else {
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.setCursor(w - 8, 2); M5.Display.print("!");
  }
}

void drawBattery() {
  int32_t w = g_dispW;
  int32_t lvl = M5.Power.getBatteryLevel();
  M5.Display.setTextSize(1);
  if (lvl < 0) {
    M5.Display.setTextColor(TFT_GRAY, TFT_BLACK);
    M5.Display.setCursor(w - 24, 14); M5.Display.print("USB");
  } else {
    M5.Display.setTextColor(lvl < 20 ? TFT_RED : (lvl < 50 ? TFT_YELLOW : TFT_GREEN), TFT_BLACK);
    M5.Display.setCursor(w - 26, 14); M5.Display.printf("%3d%%", (int)lvl);
  }
}

void drawScreen() {
  M5.Display.fillScreen(TFT_BLACK);
  drawHeader(); drawBattery();
  if (!g_status.isEmpty()) {
    M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
    M5.Display.setCursor(0, STATUS_Y); M5.Display.print(g_status.c_str());
  }
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  int32_t bottom = g_dispH - 2;
  int32_t linesPerScreen = (bottom - top) / LINE_HEIGHT;
  if (linesPerScreen <= 0) linesPerScreen = 1;
  for (size_t i = g_scroll, n = 0; i < g_lines.size() && n < (size_t)linesPerScreen; i++, n++) {
    M5.Display.setCursor(MARGIN_X, top + n * LINE_HEIGHT);
    M5.Display.print(g_lines[i].c_str());
  }
  M5.Display.display();
}

void setStatus(const String& text) { g_status = text; drawScreen(); }

// UTF-8-aware разбиение
static size_t utf8CharLen(uint8_t c) {
  return (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0) ? 2 : ((c & 0xF0) == 0xE0) ? 3 : 4;
}

size_t utf8Len(const String& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.length(); ) {
    size_t len = utf8CharLen((uint8_t)s[i]);
    if (i + len > s.length()) len = 1;
    i += len; n++;
  }
  return n;
}

String utf8TrimBytes(const String& s, size_t maxBytes) {
  size_t i = 0;
  while (i < s.length()) {
    size_t len = utf8CharLen((uint8_t)s[i]);
    if (i + len > s.length()) break;
    if (i + len > maxBytes) break;
    i += len;
  }
  return s.substring(0, i);
}

std::vector<String> wrapText(const String& text, size_t maxChars) {
  std::vector<String> lines;
  if (maxChars == 0) return lines;
  String cur;
  size_t curLen = 0;
  for (size_t i = 0; i < text.length(); ) {
    size_t len = utf8CharLen((uint8_t)text[i]);
    if (i + len > text.length()) len = 1;
    uint8_t c = (uint8_t)text[i];
    if (c == '\n') {
      if (!cur.isEmpty()) { lines.push_back(cur); cur = ""; curLen = 0; }
      else lines.push_back("");
      i += len; continue;
    }
    cur += text.substring(i, i + len);
    curLen++;
    i += len;
    if (curLen >= maxChars) {
      int sp = cur.lastIndexOf(' ');
      if (sp > 0 && (size_t)(sp + 1) < cur.length()) {
        lines.push_back(cur.substring(0, (size_t)sp));
        cur = cur.substring((size_t)(sp + 1));
        curLen = utf8Len(cur);
      } else {
        lines.push_back(cur); cur = ""; curLen = 0;
      }
    }
  }
  if (!cur.isEmpty()) lines.push_back(cur);
  return lines;
}

void displayResponse() { drawScreen(); }

void setResponse(const String& text) {
  g_response = text;
  g_lines = wrapText(text, computeCharsPerLine());
  g_scroll = 0;
  displayResponse();
}

void scrollResponse(int lines) {
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  int32_t bottom = g_dispH - 2;
  size_t linesPerScreen = ((size_t)(bottom - top)) / LINE_HEIGHT;
  if (linesPerScreen == 0) linesPerScreen = 1;
  size_t maxScroll = (g_lines.size() > linesPerScreen) ? g_lines.size() - linesPerScreen : 0;
  int next = (int)g_scroll + lines;
  if (next < 0) next = 0;
  if ((size_t)next > maxScroll) next = (int)maxScroll;
  g_scroll = (size_t)next;
  drawScreen();
}

// RMS
int computeRms(const uint8_t* data, size_t len) {
  size_t samples = len / 2;
  if (samples == 0) return 0;
  uint64_t sum = 0;
  for (size_t i = 0; i < samples; i++) {
    int16_t s = (int16_t)((data[2 * i] | ((uint16_t)data[2 * i + 1] << 8)));
    sum += (uint64_t)s * (uint64_t)s;
  }
  return (int)sqrt((double)(sum / samples));
}

// Звуковые сигналы
void beep(int times) {
  for (int i = 0; i < times; i++) {
    M5.Speaker.tone(1000, 60);
    delay(120);
  }
}

// Экран записи (сохранён для функций записи — не вызывается в DHOIX STUDY)
void drawRecordingUI(uint32_t elapsedMs, int rms) {
  M5.Display.fillScreen(TFT_BLACK);
  drawHeader(); drawBattery();
  M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(0, STATUS_Y); M5.Display.print("Слушаю...");
  M5.Display.setCursor(0, STATUS_Y + LINE_HEIGHT);
  M5.Display.printf("%02d:%02d", (int)(elapsedMs / 60000), (int)((elapsedMs / 1000) % 60));
  int32_t w = g_dispW;
  int barW = (rms >= 3000) ? (int)(w - 4) : ((rms * (int)(w - 4)) / 3000);
  M5.Display.drawRect(2, BAR_Y, w - 4, BAR_H, TFT_WHITE);
  if (barW > 0) M5.Display.fillRect(2, BAR_Y, barW, BAR_H, TFT_GREEN);
  if ((millis() / 300) % 2 == 0) M5.Display.fillCircle(10, STATUS_Y + 4, 3, TFT_YELLOW);
  M5.Display.display();
}

// --- Запись микрофона (сохранён из оригинала — не вызывается в DHOIX STUDY) ---
void micBufferRelease(void* args, void* data, size_t length) {
  (void)args;
  if (!g_recStage) return;
  const uint8_t* stage0 = g_recStage->data();
  const uint8_t* stage1 = g_recStage->data() + REC_BLOCK_BYTES;
  int half = -1;
  if ((const uint8_t*)data == stage0) half = 0;
  else if ((const uint8_t*)data == stage1) half = 1;
  if (half < 0) return;
  if (length == 0 || !g_recOut) {
    g_recStageFree.fetch_or((uint8_t)(1 << half), std::memory_order_acq_rel);
    return;
  }
  uint32_t ready = g_recReady.load(std::memory_order_relaxed);
  if (ready >= g_recMax || (size_t)ready + length > g_recMax) {
  } else {
    memcpy(g_recOut->data() + ready, data, length);
    g_recReady.store(ready + (uint32_t)length, std::memory_order_release);
  }
  g_recStageFree.fetch_or((uint8_t)(1 << half), std::memory_order_acq_rel);
}

bool recordAudio(PsramVector& out) {
  if (g_recording) return false;
  g_recording = true;
  beep(1);
  M5.Speaker.end();
  if (!M5.Mic.isEnabled() || !M5.Mic.begin()) {
    M5.Speaker.begin();
    g_recording = false;
    setResponse("Не удалось запустить микрофон");
    return false;
  }
  const size_t maxBytes = (size_t)SAMPLE_RATE * sizeof(int16_t) * MAX_RECORD_SECONDS;
  try {
    if (out.capacity() < maxBytes) out.resize(maxBytes);
  } catch (const std::bad_alloc&) {
    M5.Mic.end(); M5.Speaker.begin(); g_recording = false;
    setResponse("Не хватает памяти для записи");
    return false;
  }
  static PsramVector stage;
  try {
    if (stage.capacity() < REC_BLOCK_BYTES * 2) stage.resize(REC_BLOCK_BYTES * 2);
  } catch (const std::bad_alloc&) {
    M5.Mic.end(); M5.Speaker.begin(); g_recording = false;
    setResponse("Не хватает памяти для записи");
    return false;
  }
  g_recOut = &out;
  g_recStage = &stage;
  g_recMax = maxBytes;
  g_recReady.store(0, std::memory_order_release);
  g_recStageFree.store(0b11, std::memory_order_release);
  M5.Mic.setBufferReleaseCallback(nullptr, micBufferRelease);

  uint32_t start = millis();
  bool stop = false;
  bool stall = false;
  uint32_t lastChangeMs = millis();
  size_t lastReady = 0, lastMask = 0b11;
  M5.update();
  while (!stop && (millis() - start) < MAX_RECORD_SECONDS * 1000UL) {
    if (M5.BtnA.wasPressed()) stop = true;
    uint8_t freeMask = g_recStageFree.load(std::memory_order_acquire);
    size_t ready = g_recReady.load(std::memory_order_acquire);
    if (!stop && freeMask != 0 && ready < maxBytes) {
      int half = (freeMask & 1) ? 0 : 1;
      uint8_t* dst = stage.data() + (size_t)half * REC_BLOCK_BYTES;
      size_t chunk = maxBytes - ready;
      if (chunk > REC_BLOCK_BYTES) chunk = REC_BLOCK_BYTES;
      g_recStageFree.fetch_and((uint8_t)~(1 << half), std::memory_order_acq_rel);
      if (!M5.Mic.record(dst, chunk, SAMPLE_RATE, false)) {
        g_recStageFree.fetch_or((uint8_t)(1 << half), std::memory_order_acq_rel);
      }
    }
    if (ready >= maxBytes) break;
    size_t rStart = (ready > REC_BLOCK_BYTES) ? ready - REC_BLOCK_BYTES : 0;
    int rms = (ready > rStart) ? computeRms(out.data() + rStart, ready - rStart) : 0;
    drawRecordingUI(millis() - start, rms);
    if (g_recStageFree.load(std::memory_order_acquire) != lastMask ||
        g_recReady.load(std::memory_order_acquire) != lastReady) {
      lastMask = g_recStageFree.load(std::memory_order_acquire);
      lastReady = g_recReady.load(std::memory_order_acquire);
      lastChangeMs = millis();
    } else if ((millis() - lastChangeMs) > REC_STALL_MS &&
               g_recStageFree.load(std::memory_order_acquire) != 0b11) {
      stall = true;
      break;
    }
    M5.update(); delay(8);
  }
  uint32_t wstart = millis();
  while (g_recStageFree.load(std::memory_order_acquire) != 0b11 &&
         (millis() - wstart) < REC_FINISH_TIMEOUT_MS) {
    M5.update(); delay(2);
  }
  bool drained = (g_recStageFree.load(std::memory_order_acquire) == 0b11);
  M5.Mic.end();
  M5.Mic.setBufferReleaseCallback(nullptr, nullptr);
  M5.Speaker.begin();
  size_t finalBytes = g_recReady.load(std::memory_order_acquire);
  out.resize(finalBytes);
  g_recOut = nullptr;
  g_recStage = nullptr;
  g_recording = false;
  size_t fullBlocks = finalBytes / REC_BLOCK_BYTES;
  size_t partialBytes = finalBytes % REC_BLOCK_BYTES;
  Serial.printf("[rec] stop reason=%s fullBlocks=%u partial=%u bytes=%u stageFree=0x%X\n",
                stall ? "stall" : (drained ? "button/max" : "timeout"),
                (unsigned)fullBlocks, (unsigned)partialBytes, (unsigned)finalBytes,
                (unsigned)g_recStageFree.load(std::memory_order_acquire));
  if (stall) { setResponse("Микрофон не даёт данных (застой"); return false; }
  if (!drained) { setResponse("Запись не завершена (таймаут). Повторите"); return false; }
  if (finalBytes < MIC_MIN_BYTES) { setResponse("Запись пуста — зажмите кнопку A дольше"); return false; }
  return true;
}

// --- Вспомогательные функции аудио ---
static void putLE16(uint8_t* p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static void putLE32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = v >> 24;
}

void buildWav(const PsramVector& pcm, PsramVector& wav) {
  const uint32_t dataLen = (uint32_t)pcm.size();
  wav.resize(44 + dataLen);
  uint8_t* w = wav.data();
  memcpy(w + 0, "RIFF", 4); putLE32(w + 4, 36 + dataLen);
  memcpy(w + 8, "WAVE", 4); memcpy(w + 12, "fmt ", 4);
  putLE32(w + 16, 16);
  putLE16(w + 20, 1);
  putLE16(w + 22, 1);
  putLE32(w + 24, SAMPLE_RATE);
  putLE32(w + 28, SAMPLE_RATE * 2);
  putLE16(w + 32, 2);
  putLE16(w + 34, 16);
  memcpy(w + 36, "data", 4); putLE32(w + 40, dataLen);
  memcpy(w + 44, pcm.data(), dataLen);
}

bool isValidWavHeader(const PsramVector& wav) {
  if (wav.size() < 44) return false;
  const uint8_t* w = wav.data();
  if (memcmp(w + 0, "RIFF", 4) != 0 || memcmp(w + 8, "WAVE", 4) != 0 ||
      memcmp(w + 12, "fmt ", 4) != 0 || memcmp(w + 36, "data", 4) != 0)
    return false;
  uint32_t dlen = (uint32_t)w[40] | ((uint32_t)w[41] << 8) | ((uint32_t)w[42] << 16) | ((uint32_t)w[43] << 24);
  return (wav.size() - 44) == dlen;
}

PsramVector buildMultipartBody(const PsramVector& wav, const char* model) {
  PsramVector body;
  body.reserve(wav.size() + 512);
  auto add = [&](const char* s) { body.insert(body.end(), s, s + strlen(s)); };
  auto addB = [&](const char* s, size_t n) { body.insert(body.end(), s, s + n); };
  add("--"); addB(BOUNDARY, strlen(BOUNDARY));
  add("\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n");
  add("Content-Type: audio/wav\r\n\r\n");
  body.insert(body.end(), wav.begin(), wav.end());
  add("\r\n--"); addB(BOUNDARY, strlen(BOUNDARY));
  add("\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n");
  addB(model, strlen(model));
  add("\r\n--"); addB(BOUNDARY, strlen(BOUNDARY)); add("--\r\n");
  return body;
}

String apiErrorString(const char* service, int httpCode, const String& body) {
  if (httpCode == 401) return String(service) + ": ошибка 401 — неверный API_KEY";
  if (httpCode == 403) return String(service) + ": ошибка 403 — доступ запрещён";
  if (httpCode == 429) return String(service) + ": ошибка 429 — превышен лимит";
  if (httpCode >= 500)  return String(service) + ": ошибка " + String(httpCode) + " — проблема на сервере";
  return String(service) + ": ошибка " + String(httpCode) + ": " + body.substring(0, 80);
}

bool tlsConfigValid() {
  return TLS_CA_CERT.length() > 0 &&
         strstr(TLS_CA_CERT.c_str(), "-----BEGIN CERTIFICATE-----") != nullptr;
}

bool configureTLS(WiFiClientSecure& wcs, const char* service) {
  if (!tlsConfigValid()) {
    Serial.printf("[TLS] %s: ОШИБКА КОНФИГУРАЦИИ — TLS_CA_CERT отсутствует или некорректен.\n", service);
    return false;
  }
  wcs.setCACert(TLS_CA_CERT.c_str());
  return true;
}

bool transcribeAudio(const PsramVector& pcm, String& text) {
  PsramVector wav;
  buildWav(pcm, wav);
  bool wavOk = isValidWavHeader(wav);
  Serial.printf("[wav] size=%u dataLen=%u header=%s\n",
                (unsigned)wav.size(), (unsigned)(wav.size() > 44 ? wav.size() - 44 : 0),
                wavOk ? "ok" : "BAD");
  if (!wavOk) {
    g_lastError = "Ошибка: некорректный заголовок WAV";
    return false;
  }
  const char* service = "Groq";
  String url = String(GROQ_BASE_URL) + "/audio/transcriptions";
  if (g_tlsError) {
    g_lastError = String(service) + ": ошибка TLS — настройте TLS_CA_CERT";
    return false;
  }
  WiFiClientSecure wcs;
  if (!configureTLS(wcs, service)) {
    g_lastError = String(service) + ": ошибка TLS — настройте TLS_CA_CERT";
    g_lastHttpCode = -2;
    return false;
  }
  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос (STT)";
    g_lastHttpCode = -3;
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(GROQ_API_KEY));
  PsramVector body = buildMultipartBody(wav, WHISPER_MODEL);
  int code = http.POST(body.data(), body.size());
  g_lastHttpCode = code;
  String resp = http.getString(); http.end();
  if (code < 0) {
    g_lastError = String(service) + " STT: ошибка сети/DNS: " + http.errorToString(code);
    return false;
  }
  if (code != 200) { g_lastError = apiErrorString(service, code, resp); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, resp)) {
    g_lastError = String(service) + " STT: некорректный JSON-ответ"; return false;
  }
  const char* t = doc["text"];
  if (!t || !*t) { g_lastError = String(service) + " STT: пустой ответ"; return false; }
  text = t;
  return true;
}

void pushHistory(const String& role, const String& content) {
  if (content.isEmpty()) return;
  String c = content;
  if (c.length() > HIST_MSG_MAX) c = c.substring(0, HIST_MSG_MAX);
  if (g_history.size() >= HIST_MAX) g_history.erase(g_history.begin());
  g_history.push_back({role, c});
}

bool shouldRetryHttp(int httpCode) {
  if (httpCode < 0) return true;
  if (httpCode == 429) return true;
  if (httpCode >= 500 && httpCode < 600) return true;
  return false;
}

// System prompt для текущего режима
static const char* aiSystemPrompt() {
  if (g_aiMode < 0 || g_aiMode >= AI_MODE_COUNT) return AI_MODE_PROMPTS[0];
  return AI_MODE_PROMPTS[g_aiMode];
}

// Генерация ответа: text -> JSON POST в Zexkora (сохранён из оригинала)
bool chatWithAI(const String& question, String& answer) {
  const char* service = "Zexkora";
  if (g_tlsError) {
    g_lastError = String(service) + ": ошибка TLS — настройте TLS_CA_CERT";
    return false;
  }
  String url = String(ZEXKORA_BASE_URL) + "/chat/completions";
  WiFiClientSecure wcs;
  if (!configureTLS(wcs, service)) {
    g_lastError = String(service) + ": ошибка TLS — настройте TLS_CA_CERT";
    g_lastHttpCode = -2;
    return false;
  }
  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос (AI)";
    g_lastHttpCode = -3;
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(ZEXKORA_API_KEY));
  http.addHeader("Content-Type", "application/json");
  const char* sysPrompt = aiSystemPrompt();
  size_t est = 128 + strlen(sysPrompt) + question.length();
  for (size_t i = 0; i < g_history.size(); i++) est += g_history[i].role.length() + g_history[i].content.length() + 64;
  size_t cap = est + 256;
  if (cap < 512) cap = 512;
  if (cap > JSON_BUF_MAX) cap = JSON_BUF_MAX;
  PsramVector body;
  try {
    body.resize(cap);
  } catch (const std::bad_alloc&) {
    http.end();
    g_lastError = String(service) + ": не хватает PSRAM для запроса";
    return false;
  }
  JsonDocument doc;
  doc["model"] = CHAT_MODEL;
  JsonArray msgs = doc["messages"].to<JsonArray>();
  JsonObject m = msgs.add<JsonObject>();
  m["role"] = "system"; m["content"] = sysPrompt;
  for (size_t i = 0; i < g_history.size(); i++) {
    JsonObject h = msgs.add<JsonObject>();
    h["role"] = g_history[i].role.c_str();
    h["content"] = g_history[i].content.c_str();
  }
  JsonObject m2 = msgs.add<JsonObject>();
  m2["role"] = "user"; m2["content"] = question.c_str();
  if (doc.overflowed()) {
    http.end();
    g_lastError = String(service) + ": история слишком длинная (переполнение JSON)";
    return false;
  }
  size_t n = serializeJson(doc, (char*)body.data(), body.size());
  if (n == 0 || n >= body.size()) {
    http.end();
    g_lastError = String(service) + ": текст запроса слишком длинный";
    return false;
  }
  int code = http.POST(body.data(), n);
  g_lastHttpCode = code;
  String resp = http.getString(); http.end();
  if (code < 0) {
    g_lastError = String(service) + ": ошибка сети/DNS: " + http.errorToString(code);
    return false;
  }
  if (code != 200) { g_lastError = apiErrorString(service, code, resp); return false; }
  JsonDocument rdoc;
  if (deserializeJson(rdoc, resp)) {
    g_lastError = String(service) + ": некорректный JSON-ответ"; return false;
  }
  const char* c = rdoc["choices"][0]["message"]["content"];
  if (!c || !*c) { g_lastError = String(service) + ": пустой ответ"; return false; }
  answer = c;
  return true;
}

// Общая обработка фразы: STT -> генерация ответа (сохранён из оригинала)
bool processUtterance(const PsramVector& pcm) {
  if (!WiFi.isConnected()) {
    if (!connectWiFi()) { setResponse("Нет сети Wi-Fi"); return false; }
  }
  setStatus("Распознаю...");
  String transcript;
  for (int i = 0; i < 2; i++) {
    if (transcribeAudio(pcm, transcript)) break;
    if (i + 1 < 2 && shouldRetryHttp(g_lastHttpCode)) {
      delay(RETRY_DELAY_MS);
    } else {
      break;
    }
  }
  if (transcript.isEmpty()) { setResponse(g_lastError); return false; }
  Serial.printf("[STT]  Распознано: %s\n", transcript.c_str());
  setStatus("Думаю...");
  String answer;
  for (int i = 0; i < 2; i++) {
    if (chatWithAI(transcript, answer)) break;
    if (i + 1 < 2 && shouldRetryHttp(g_lastHttpCode)) {
      delay(RETRY_DELAY_MS);
    } else {
      break;
    }
  }
  if (answer.isEmpty()) { setResponse(g_lastError); return false; }
  pushHistory("user", transcript);
  pushHistory("assistant", answer);
  setStatus("Отвечаю");
  setResponse(answer);
  return true;
}

// ========================= DHOIX STUDY: processTextQuestion =========================
// Текстовый вопрос -> chatWithAI (неблокирующий, отдельный поток).
// Не вызывает transcribeAudio, не запускает микрофон, не вызывает processUtterance.
// История добавляется ТОЛЬКО после успеха.
void processTextQuestion(const String& text) {
  if (g_aiReq.inProgress) return;  // нет параллельных запросов
  // Присоединяем предыдущий поток, если он ещё идёт.
  if (g_aiThread.joinable()) g_aiThread.join();

  if (!WiFi.isConnected()) {
    if (!connectWiFi()) {
      setResponse("Нет сети Wi-Fi");
      return;
    }
  }
  if (text.isEmpty()) {
    setResponse("Вопрос не может быть пустым");
    return;
  }

  g_aiReq.inProgress = true;
  g_aiReq.done = false;
  g_aiReq.question = text;
  g_aiReq.answer = "";
  g_aiReq.error = "";
  g_aiReq.mode = g_aiMode;
  setStatus("Думаю...");

  // Запускаем поток — фоновая работа: только chatWithAI (HTTP+JSON), без рисования.
  g_aiThread = std::thread([&]() {
    String answer;
    bool ok = false;
    for (int i = 0; i < 2; i++) {
      ok = chatWithAI(g_aiReq.question, answer);
      if (ok) break;
      if (i + 1 < 2 && shouldRetryHttp(g_lastHttpCode)) {
        delay(RETRY_DELAY_MS);
      } else {
        break;
      }
    }
    if (ok) {
      g_aiReq.answer = answer;
    } else {
      g_aiReq.error = g_lastError;
    }
    g_aiReq.inProgress = false;
    g_aiReq.done = true;
  });
}

// Проверка завершения AI-запроса (из главного цикла). Возвращает true, если
// запрос завершился и можно обновить экран.
bool checkAiDone() {
  if (!g_aiReq.done) return false;
  if (g_aiThread.joinable()) g_aiThread.join();
  g_aiReq.done = false;
  if (!g_aiReq.error.isEmpty()) {
    setResponse(g_aiReq.error);
    beep(3);
  } else {
    // Успех: добавляем в историю ровно один раз.
    pushHistory("user", g_aiReq.question);
    pushHistory("assistant", g_aiReq.answer);
    setStatus("Отвечаю");
    setResponse(g_aiReq.answer);
    beep(2);
  }
  g_aiReq.question = "";
  g_aiReq.answer = "";
  g_aiReq.error = "";
  return true;
}

// Helper для тестов: проверка, что AI-запрос завершился.
bool g_aiReq_done() { return g_aiReq.done; }

// Очистка истории
void clearHistory() {
  g_history.clear();
  g_scroll = 0;
  setResponse("Диалог очищен");
}

// ========================= Энергосбережение =========================
void enterSleep() {
  Serial.println("[sleep] Экран и Wi-Fi отключены (low-power sleep)");
  M5.Display.setBrightness(0);
  WiFi.disconnect(true);
  g_state = ST_SLEEP;
}

void wakeUp() {
  Serial.println("[wake] Пробуждение по кнопке");
  M5.Display.setBrightness(255);
  if (!WiFi.isConnected()) connectWiFi();
  setStatus("Готов");
  g_state = ST_IDLE;
  g_lastActivity = millis();
}

void sleepLoop() {
  M5.update();
  // LWD: любое нажатие A/B (GPIO) или C (BtnPWR) — пробуждение.
  bool aPressed = dhoix_btn_read_raw(DHOIX_BTN_A_GPIO) == LOW;
  bool bPressed = dhoix_btn_read_raw(DHOIX_BTN_B_GPIO) == LOW;
  if (aPressed || bPressed || M5.BtnPWR.isPressed() ||
      M5.BtnA.isPressed() || M5.BtnB.isPressed()) {
    wakeUp();
  }
}

// ========================= DHOIX STUDY: рендеринг экранов =========================
// Рисует строку с кастомным шрифтом (кириллица).
static void drawLineCustom(int32_t x, int32_t y, const String& s, int32_t color) {
  dhoix_draw_string(M5.Display, x, y, s.c_str(), color);
}

// Заполнение строки текстом с кастомным шрифтом.
static void drawTextBlock(int32_t x, int32_t y, const String& s, int32_t color, int32_t maxWidth) {
  std::vector<String> lines = dhoix_wrap(s, maxWidth);
  for (size_t i = 0; i < lines.size(); i++) {
    drawLineCustom(x, y + (int32_t)i * DHOIX_LINE_HEIGHT, lines[i], color);
  }
}

// Фон и заголовок для DHOIX STUDY экранов.
static void drawBase(const String& title) {
  M5.Display.fillScreen(TFT_BLACK);
  drawHeader();
  drawBattery();
  M5.Display.setTextSize(1);
  M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(0, STATUS_Y);
  M5.Display.print(title.c_str());
}

// ===== Главное меню =====
static const char* MENU_ITEMS[] = {
  "Шпаргалки",
  "DeepSeek AI",
  "Калькулятор",
  "Тесты",
  "История",
  "Настройки",
};
#define MENU_COUNT 6

static void drawMenu() {
  drawBase("Меню");
  int32_t top = STATUS_Y + LINE_HEIGHT + 4;
  for (int i = 0; i < MENU_COUNT; i++) {
    int32_t y = top + i * DHOIX_LINE_HEIGHT;
    if (i == g_menuSel) {
      M5.Display.fillRect(0, y - 1, g_dispW, DHOIX_LINE_HEIGHT, TFT_CYAN);
      drawLineCustom(2, y, String(MENU_ITEMS[i]), TFT_BLACK);
    } else {
      drawLineCustom(2, y, String(MENU_ITEMS[i]), TFT_WHITE);
    }
  }
  M5.Display.display();
}

// ===== Шпаргалки: список предметов =====
static void drawCheatList() {
  drawBase("Шпаргалки");
  int32_t top = STATUS_Y + LINE_HEIGHT + 4;
  for (int i = 0; i < DHOIX_SUBJECT_COUNT; i++) {
    int32_t y = top + i * DHOIX_LINE_HEIGHT;
    if (i == g_cheatSubject) {
      M5.Display.fillRect(0, y - 1, g_dispW, DHOIX_LINE_HEIGHT, TFT_CYAN);
      drawLineCustom(2, y, String(DHOIX_SUBJECTS[i].name), TFT_BLACK);
    } else {
      drawLineCustom(2, y, String(DHOIX_SUBJECTS[i].name), TFT_WHITE);
    }
  }
  M5.Display.display();
}

// ===== Шпаргалки: просмотр темы =====
static void drawCheatView() {
  drawBase("Шпаргалка");
  const DhoixSubject* subj = dhoix_get_subject(g_cheatSubject);
  if (!subj) { setResponse("Ошибка предмета"); g_screen = SC_MENU; return; }
  if (g_cheatTopic >= subj->count) g_cheatTopic = 0;
  if (g_cheatTopic < 0) g_cheatTopic = subj->count - 1;
  const DhoixCheat& c = subj->cheats[g_cheatTopic];
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  int32_t maxW = g_dispW - 2;
  int32_t y = top;
  // Заголовок темы.
  drawLineCustom(0, y, String(c.title), TFT_YELLOW);
  y += DHOIX_LINE_HEIGHT + 2;
  // Формула/правило.
  drawLineCustom(0, y, "Правило:", TFT_GREEN);
  y += DHOIX_LINE_HEIGHT;
  drawTextBlock(0, y, String(c.formula), TFT_WHITE, maxW);
  y += (int32_t)dhoix_wrap(String(c.formula), maxW).size() * DHOIX_LINE_HEIGHT + 2;
  // Пример.
  drawLineCustom(0, y, "Пример:", TFT_CYAN);
  y += DHOIX_LINE_HEIGHT;
  drawTextBlock(0, y, String(c.example), TFT_WHITE, maxW);
  y += (int32_t)dhoix_wrap(String(c.example), maxW).size() * DHOIX_LINE_HEIGHT + 2;
  // Ошибки.
  if (y + DHOIX_LINE_HEIGHT < g_dispH - 2) {
    drawLineCustom(0, y, "Ошибка:", TFT_RED);
    y += DHOIX_LINE_HEIGHT;
    drawTextBlock(0, y, String(c.error), TFT_WHITE, maxW);
  }
  // Подсказка.
  if (y + DHOIX_LINE_HEIGHT < g_dispH - 2) {
    drawLineCustom(0, g_dispH - DHOIX_LINE_HEIGHT - 2, "C: назад  A/B: темы", TFT_GRAY);
  }
  M5.Display.display();
}

// ===== DeepSeek AI: выбор режима =====
static const char* AI_MODE_NAMES[] = {
  "Кратко",
  "Подробно",
  "Как 7-му классу",
  "Пошагово",
  "Формулу",
  "Проверить решение",
};
static void drawAiMode() {
  drawBase("Режим AI");
  int32_t top = STATUS_Y + LINE_HEIGHT + 4;
  for (int i = 0; i < AI_MODE_COUNT; i++) {
    int32_t y = top + i * DHOIX_LINE_HEIGHT;
    if (i == g_aiMode) {
      M5.Display.fillRect(0, y - 1, g_dispW, DHOIX_LINE_HEIGHT, TFT_CYAN);
      drawLineCustom(2, y, String(AI_MODE_NAMES[i]), TFT_BLACK);
    } else {
      drawLineCustom(2, y, String(AI_MODE_NAMES[i]), TFT_WHITE);
    }
  }
  M5.Display.display();
}

// ===== DeepSeek AI: клавиатура =====
static void drawKeyboard() {
  drawBase("Вопрос");
  // Текст ввода.
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  drawLineCustom(0, top, "Ввод:", TFT_GREEN);
  top += DHOIX_LINE_HEIGHT;
  // Отображаем текст (обрезка по ширине).
  String shown = g_kb.text;
  int32_t maxW = g_dispW - 2;
  std::vector<String> wrapped = dhoix_wrap(shown, maxW);
  for (size_t i = 0; i < wrapped.size() && i < 3; i++) {
    drawLineCustom(0, top + (int32_t)i * DHOIX_LINE_HEIGHT, wrapped[i], TFT_WHITE);
  }
  // Индикатор длины.
  int32_t charCount = (int32_t)kb_char_count(g_kb.text);
  drawLineCustom(0, top + 3 * DHOIX_LINE_HEIGHT,
                 String("Символов: ") + String(charCount) + "/" + String(DHOIX_KB_MAX_CHARS),
                 charCount >= DHOIX_KB_MAX_CHARS ? TFT_RED : TFT_GRAY);
  // Слой.
  const char* layoutNames[] = {"RU", "EN", "123"};
  drawLineCustom(0, top + 4 * DHOIX_LINE_HEIGHT,
                 String("Слой: ") + String(layoutNames[g_kb.layout]), TFT_CYAN);

  // Клавиши.
  int32_t ky = top + 5 * DHOIX_LINE_HEIGHT + 4;
  std::vector<DhoixKey> keys = dhoix_kb_page_keys(g_kb);
  int32_t keyW = (g_dispW - 6) / 4;  // 4 столбца
  int32_t keyH = 18;
  for (size_t i = 0; i < keys.size(); i++) {
    int32_t col = i % 4;
    int32_t row = i / 4;
    int32_t x = 2 + col * (keyW + 2);
    int32_t y = ky + row * (keyH + 2);
    bool selected = ((int)i == g_kb.keyCursor);
    if (selected) {
      M5.Display.fillRect(x, y, keyW, keyH, TFT_CYAN);
    } else {
      M5.Display.drawRect(x, y, keyW, keyH, TFT_WHITE);
    }
    // Метка.
    int32_t labelX = x + (keyW - 4) / 2;
    const DhoixKey& key = keys[i];
    if (key.label[0] != '\0' && key.label[0] != ' ') {
      drawLineCustom(labelX, y + 3, String(key.label), selected ? TFT_BLACK : TFT_WHITE);
    } else {
      // Пробел — рисуем "_".
      drawLineCustom(labelX, y + 3, "_", selected ? TFT_BLACK : TFT_WHITE);
    }
  }
  M5.Display.display();
}

// ===== DeepSeek AI: результат =====
static void drawAiResult() {
  drawScreen();  // используем обычный экран ответа
}

// ===== Калькулятор =====
static const char* CALC_KEYS[] = {
  "7", "8", "9", "C",
  "4", "5", "6", "DEL",
  "1", "2", "3", "=",
  "0", ".", "+/-", "/",
  "(", ")", "*", "-",
  "%", "+", "", "",
};
#define CALC_KEY_COUNT 22
int g_calcCursor = 0;
String g_calcExpr = "";

static void drawCalculator() {
  drawBase("Калькулятор");
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  // Выражение.
  drawLineCustom(0, top, "Выражение:", TFT_GREEN);
  top += DHOIX_LINE_HEIGHT;
  drawLineCustom(0, top, g_calcExpr, TFT_WHITE);
  top += DHOIX_LINE_HEIGHT + 2;
  // Результат.
  if (g_calcDone) {
    if (g_calcResult.ok) {
      char buf[24];
      snprintf(buf, sizeof(buf), "= %.6g", g_calcResult.value);
      drawLineCustom(0, top, String(buf), TFT_CYAN);
    } else {
      const char* errMsg = "Ошибка";
      if (g_calcResult.err == dhoix_calc::CalcError::DivByZero) errMsg = "Делить на 0";
      else if (g_calcResult.err == dhoix_calc::CalcError::InvalidExpr) errMsg = "Неверно выражение";
      else if (g_calcResult.err == dhoix_calc::CalcError::TooLong) errMsg = "Слишком длинно";
      else if (g_calcResult.err == dhoix_calc::CalcError::Overflow) errMsg = "Переполнение";
      drawLineCustom(0, top, String(errMsg), TFT_RED);
    }
  }
  top += DHOIX_LINE_HEIGHT + 4;
  // Клавиши.
  int32_t keyW = (g_dispW - 8) / 4;
  int32_t keyH = 16;
  for (int i = 0; i < CALC_KEY_COUNT; i++) {
    int32_t col = i % 4;
    int32_t row = i / 4;
    int32_t x = 4 + col * (keyW + 2);
    int32_t y = top + row * (keyH + 2);
    bool selected = (i == g_calcCursor);
    if (selected) M5.Display.fillRect(x, y, keyW, keyH, TFT_CYAN);
    else M5.Display.drawRect(x, y, keyW, keyH, TFT_WHITE);
    if (CALC_KEYS[i][0] != '\0') {
      int32_t labelX = x + (keyW - 4) / 2;
      drawLineCustom(labelX, y + 2, String(CALC_KEYS[i]), selected ? TFT_BLACK : TFT_WHITE);
    }
  }
  M5.Display.display();
}

// Обработать нажатие клавиши калькулятора.
static void calcPressKey(int idx) {
  const char* key = CALC_KEYS[idx];
  if (key[0] == '\0') return;
  if (strcmp(key, "C") == 0) {
    g_calcExpr = "";
    g_calcDone = false;
    return;
  }
  if (strcmp(key, "DEL") == 0) {
    if (g_calcExpr.length() > 0) {
      // Удаляем последний UTF-8 символ.
      uint8_t c = (uint8_t)g_calcExpr[g_calcExpr.length() - 1];
      size_t len = 1;
      if (c < 0x80) len = 1;
      else if ((c & 0xE0) == 0xC0) len = 2;
      else if ((c & 0xF0) == 0xE0) len = 3;
      else len = 4;
      if (g_calcExpr.length() >= len) {
        g_calcExpr = g_calcExpr.substring(0, g_calcExpr.length() - len);
      }
    }
    g_calcDone = false;
    return;
  }
  if (strcmp(key, "=") == 0) {
    g_calcResult = dhoix_calc::evaluateFull(g_calcExpr);
    g_calcDone = true;
    return;
  }
  if (g_calcExpr.length() >= dhoix_calc::EXPR_MAX) return;
  g_calcExpr += key;
  g_calcDone = false;
}

// ===== Тесты: список предметов =====
static void drawTestList() {
  drawBase("Тесты");
  int32_t top = STATUS_Y + LINE_HEIGHT + 4;
  for (int i = 0; i < DHOIX_TEST_SUBJECT_COUNT; i++) {
    int32_t y = top + i * DHOIX_LINE_HEIGHT;
    if (i == g_testSubject) {
      M5.Display.fillRect(0, y - 1, g_dispW, DHOIX_LINE_HEIGHT, TFT_CYAN);
      drawLineCustom(2, y, String(DHOIX_TEST_SUBJECTS[i].name), TFT_BLACK);
    } else {
      drawLineCustom(2, y, String(DHOIX_TEST_SUBJECTS[i].name), TFT_WHITE);
    }
  }
  M5.Display.display();
}

// ===== Тесты: вопрос =====
static void drawTestQ() {
  drawBase("Тест");
  const DhoixTestQuestion* q = dhoix_get_question(g_testSubject, g_testTopic, g_testQ);
  if (!q) { setResponse("Ошибка вопроса"); g_screen = SC_TEST_LIST; return; }
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  int32_t maxW = g_dispW - 2;
  // Вопрос.
  drawTextBlock(0, top, String(q->text), TFT_YELLOW, maxW);
  top += (int32_t)dhoix_wrap(String(q->text), maxW).size() * DHOIX_LINE_HEIGHT + 4;
  // Варианты.
  for (uint8_t i = 0; i < q->optionCount; i++) {
    int32_t y = top + i * DHOIX_LINE_HEIGHT;
    String opt = String("  ") + String((char)('A' + i)) + ". " + String(q->options[i]);
    if ((int)i == g_testSel) {
      M5.Display.fillRect(0, y - 1, g_dispW, DHOIX_LINE_HEIGHT, TFT_CYAN);
      drawLineCustom(0, y, opt, TFT_BLACK);
    } else {
      drawLineCustom(0, y, opt, TFT_WHITE);
    }
  }
  // Подсказка.
  int32_t hintY = top + q->optionCount * DHOIX_LINE_HEIGHT + 2;
  if (hintY + DHOIX_LINE_HEIGHT < g_dispH - 2) {
    drawLineCustom(0, hintY, "A/B: вариант  C: ответ", TFT_GRAY);
  }
  M5.Display.display();
}

// ===== Тесты: результат =====
static void drawTestResult() {
  drawBase("Результат");
  const DhoixTestQuestion* q = dhoix_get_question(g_testSubject, g_testTopic, g_testQ - 1);
  int32_t top = STATUS_Y + LINE_HEIGHT + 4;
  if (q) {
    bool correct = dhoix_check_answer(q, g_testSel);
    drawLineCustom(0, top, correct ? "Верно!" : "Неверно", correct ? TFT_GREEN : TFT_RED);
    top += DHOIX_LINE_HEIGHT + 2;
    drawLineCustom(0, top, "Объяснение:", TFT_CYAN);
    top += DHOIX_LINE_HEIGHT;
    drawTextBlock(0, top, String(q->explain), TFT_WHITE, g_dispW - 2);
    top += (int32_t)dhoix_wrap(String(q->explain), g_dispW - 2).size() * DHOIX_LINE_HEIGHT + 4;
  }
  // Счёт.
  drawLineCustom(0, top,
                 String("Очки: ") + String(g_testScore) + "/" + String(g_testTotal),
                 TFT_YELLOW);
  top += DHOIX_LINE_HEIGHT + 2;
  if (top + DHOIX_LINE_HEIGHT < g_dispH - 2) {
    drawLineCustom(0, top, "C: дальше  B: назад", TFT_GRAY);
  }
  M5.Display.display();
}

// ===== История =====
static void drawHistory() {
  drawBase("История");
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  int32_t bottom = g_dispH - 2;
  int32_t linesPerScreen = (bottom - top) / DHOIX_LINE_HEIGHT;
  if (linesPerScreen <= 0) linesPerScreen = 1;
  // Формируем текст истории.
  String histText = "";
  for (size_t i = 0; i < g_history.size(); i++) {
    histText += (g_history[i].role == String("user") ? String("Я: ") : String("AI: ")) + g_history[i].content + "\n";
  }
  if (histText.isEmpty()) histText = "История пуста\n";
  std::vector<String> lines = dhoix_wrap(histText, g_dispW - 2);
  size_t maxScroll = (lines.size() > (size_t)linesPerScreen) ? lines.size() - linesPerScreen : 0;
  if (g_scroll > maxScroll) g_scroll = maxScroll;
  for (size_t i = g_scroll, n = 0; i < lines.size() && n < (size_t)linesPerScreen; i++, n++) {
    drawLineCustom(0, top + (int32_t)n * DHOIX_LINE_HEIGHT, lines[i], TFT_WHITE);
  }
  // Подсказка.
  if (linesPerScreen > 0 && g_scroll + linesPerScreen < lines.size()) {
    drawLineCustom(0, g_dispH - DHOIX_LINE_HEIGHT - 2, "A: вниз  B: вверх  C: очистить", TFT_GRAY);
  } else {
    drawLineCustom(0, g_dispH - DHOIX_LINE_HEIGHT - 2, "A/B: прокрутка  C: очистить", TFT_GRAY);
  }
  M5.Display.display();
}

// ===== Настройки =====
static void drawSettings() {
  drawBase("Настройки");
  int32_t top = STATUS_Y + LINE_HEIGHT + 4;
  drawLineCustom(0, top, "Wi-Fi:", TFT_GREEN);
  drawLineCustom(0, top + DHOIX_LINE_HEIGHT,
                 WiFi.isConnected() ? "Подключено" : "Не подключён",
                 WiFi.isConnected() ? TFT_GREEN : TFT_RED);
  top += 2 * DHOIX_LINE_HEIGHT + 2;
  drawLineCustom(0, top, "DeepSeek:", TFT_GREEN);
  drawLineCustom(0, top + DHOIX_LINE_HEIGHT,
                 g_tlsError ? "Ошибка TLS (CA не задан)" : "API настроен",
                 g_tlsError ? TFT_RED : TFT_GREEN);
  top += 2 * DHOIX_LINE_HEIGHT + 2;
  drawLineCustom(0, top, "Режим AI:", TFT_GREEN);
  drawLineCustom(0, top + DHOIX_LINE_HEIGHT, String(AI_MODE_NAMES[g_aiMode]), TFT_CYAN);
  top += 2 * DHOIX_LINE_HEIGHT + 2;
  drawLineCustom(0, top, "Кнопки: A/B/C", TFT_GRAY);
  top += DHOIX_LINE_HEIGHT + 2;
  drawLineCustom(0, top, "C: назад", TFT_GRAY);
  M5.Display.display();
}

// ===== Рендер текущего экрана =====
static void drawCurrentScreen() {
  switch (g_screen) {
    case SC_MENU:        drawMenu(); break;
    case SC_CHEAT_LIST:  drawCheatList(); break;
    case SC_CHEAT_VIEW:  drawCheatView(); break;
    case SC_AI_MODE:     drawAiMode(); break;
    case SC_AI_KB:       drawKeyboard(); break;
    case SC_AI_RESULT:   drawAiResult(); break;
    case SC_CALC:        drawCalculator(); break;
    case SC_TEST_LIST:   drawTestList(); break;
    case SC_TEST_Q:      drawTestQ(); break;
    case SC_TEST_RESULT: drawTestResult(); break;
    case SC_HISTORY:     drawHistory(); break;
    case SC_SETTINGS:    drawSettings(); break;
  }
}

// ========================= Setup / Loop =========================
void setup() {
  Serial.begin(115200); Serial.println();
  Serial.println("[init] DHOIX STUDY — M5StickC Plus2");
  auto cfg = M5.config();
  M5.begin(cfg);
  M5.Display.setRotation(1);
  syncDisplaySize();
  M5.Display.setBrightness(255);
  M5.Display.setTextWrap(true); M5.Display.setTextSize(1);
  M5.Speaker.setVolume(255);
  auto mcfg = M5.Mic.config(); mcfg.sample_rate = SAMPLE_RATE; M5.Mic.config(mcfg);

  // Настройка кнопок A/B (GPIO37/GPIO39) как входов с pull-up.
  // Без INPUT_PULLUP пин висит с неопределённым состоянием — чтение
  // нестабильно. C (GPIO35) управляется M5Unified (BtnPWR).
  pinMode(DHOIX_BTN_A_GPIO, INPUT_PULLUP);
  pinMode(DHOIX_BTN_B_GPIO, INPUT_PULLUP);

  // Инициализация состояния DHOIX STUDY.
  dhoix_kb_init(g_kb);
  dhoix_btn_init(g_btn);
  g_screen = SC_MENU;
  g_menuSel = 0;
  g_aiMode = 0;
  g_cheatSubject = 0;
  g_cheatTopic = 0;
  g_testSubject = 0;
  g_testTopic = 0;
  g_testQ = 0;
  g_testSel = 0;
  g_testScore = 0;
  g_testTotal = 0;
  g_testDone = 0;
  g_calcExpr = "";
  g_calcDone = false;

  // Проверка TLS.
  g_tlsError = !tlsConfigValid();

  g_lastActivity = millis();
  setStatus("Wi-Fi...");
  if (connectWiFi()) {
    setStatus("Готов");
  } else {
    setStatus("Нет Wi-Fi");
    setResponse("Не удалось подключиться к Wi-Fi\nПроверьте SSID и пароль");
  }
  drawCurrentScreen();
}

// Обновление кнопок: A/B через GPIO, C через BtnPWR.
// Возвращает битовую маску событий: bit0 = A, bit1 = B, bit2 = C.
static uint8_t updateButtons() {
  uint32_t now = millis();
  uint8_t events = 0;
  bool aRaw = dhoix_btn_read_raw(DHOIX_BTN_A_GPIO) == LOW;
  bool bRaw = dhoix_btn_read_raw(DHOIX_BTN_B_GPIO) == LOW;
  dhoix_btn_update_ab(g_btn.a, aRaw, now);
  dhoix_btn_update_ab(g_btn.b, bRaw, now);
  bool aEdge = dhoix_btn_a_pressed(g_btn);
  bool bEdge = dhoix_btn_b_pressed(g_btn);
  // C через M5.BtnPWR.
  bool cWasPressed = M5.BtnPWR.wasPressed();
  bool cIsPressed = M5.BtnPWR.isPressed();
  dhoix_btn_update_c(g_btn, cWasPressed, cIsPressed, now);
  bool cEdge = dhoix_btn_c_pressed(g_btn);
  if (aEdge) events |= 0x1;
  if (bEdge) events |= 0x2;
  if (cEdge) events |= 0x4;
  // Сбросить edge-флаги.
  dhoix_btn_clear_a(g_btn);
  dhoix_btn_clear_b(g_btn);
  dhoix_btn_clear_c(g_btn);
  // Сбросить M5.BtnPWR edge (wasPressed сбрасывает внутренний flag).
  (void)M5.BtnPWR.wasPressed();  // гарантируем сброс
  return events;
}

void loop() {
  M5.update();
  uint32_t now = millis();

  switch (g_state) {
  case ST_SLEEP:
    sleepLoop();
    break;

  case ST_IDLE: {
    // Авто-переподключение Wi-Fi.
    static uint32_t lastWifiTry = 0;
    if (!WiFi.isConnected() && millis() - lastWifiTry > WIFI_RETRY_MS) {
      lastWifiTry = millis();
      if (connectWiFi()) setStatus("Готов");
    }

    // Обновление кнопок.
    uint8_t btn = updateButtons();
    bool aPressed = (btn & 0x1) != 0;
    bool bPressed = (btn & 0x2) != 0;
    bool cPressed = (btn & 0x4) != 0;

    // Проверка завершения AI-запроса.
    if (g_aiReq.done) {
      checkAiDone();
    }

    // Обработка навигации по экранам.
    switch (g_screen) {
    case SC_MENU: {
      if (aPressed) { g_menuSel = (g_menuSel + 1) % MENU_COUNT; g_lastActivity = now; }
      if (bPressed) { g_menuSel = (g_menuSel - 1 + MENU_COUNT) % MENU_COUNT; g_lastActivity = now; }
      if (cPressed) {
        g_lastActivity = now;
        switch (g_menuSel) {
          case 0: g_cheatSubject = 0; g_cheatTopic = 0; g_screen = SC_CHEAT_LIST; break;
          case 1: g_screen = SC_AI_MODE; break;
          case 2: g_calcExpr = ""; g_calcDone = false; g_calcCursor = 0; g_screen = SC_CALC; break;
          case 3: g_testSubject = 0; g_testTopic = 0; g_testQ = 0; g_testSel = 0;
                  g_testScore = 0; g_testDone = 0; g_screen = SC_TEST_LIST; break;
          case 4: g_scroll = 0; g_screen = SC_HISTORY; break;
          case 5: g_screen = SC_SETTINGS; break;
        }
      }
      break;
    }
    case SC_CHEAT_LIST: {
      if (aPressed) { g_cheatSubject = (g_cheatSubject + 1) % DHOIX_SUBJECT_COUNT; g_lastActivity = now; }
      if (bPressed) { g_cheatSubject = (g_cheatSubject - 1 + DHOIX_SUBJECT_COUNT) % DHOIX_SUBJECT_COUNT; g_lastActivity = now; }
      if (cPressed) {
        g_cheatTopic = 0;
        g_screen = SC_CHEAT_VIEW;
        g_lastActivity = now;
      }
      break;
    }
    case SC_CHEAT_VIEW: {
      if (aPressed) {
        const DhoixSubject* subj = dhoix_get_subject(g_cheatSubject);
        if (subj) { g_cheatTopic = (g_cheatTopic + 1) % subj->count; }
        g_lastActivity = now;
      }
      if (bPressed) {
        const DhoixSubject* subj = dhoix_get_subject(g_cheatSubject);
        if (subj) { g_cheatTopic = (g_cheatTopic - 1 + subj->count) % subj->count; }
        g_lastActivity = now;
      }
      if (cPressed) { g_screen = SC_CHEAT_LIST; g_lastActivity = now; }
      break;
    }
    case SC_AI_MODE: {
      if (aPressed) { g_aiMode = (g_aiMode + 1) % AI_MODE_COUNT; g_lastActivity = now; }
      if (bPressed) { g_aiMode = (g_aiMode - 1 + AI_MODE_COUNT) % AI_MODE_COUNT; g_lastActivity = now; }
      if (cPressed) {
        dhoix_kb_init(g_kb);
        g_kb.active = true;
        g_screen = SC_AI_KB;
        g_lastActivity = now;
      }
      break;
    }
    case SC_AI_KB: {
      // Навигация по клавишам.
      if (aPressed) { dhoix_kb_key_next(g_kb); g_lastActivity = now; }
      if (bPressed) { dhoix_kb_key_prev(g_kb); g_lastActivity = now; }
      if (cPressed) {
        DhoixKey key = dhoix_kb_current_key(g_kb);
        bool exitKb = dhoix_kb_press_key(g_kb, key);
        g_lastActivity = now;
        if (key.action == KB_ACT_SEND && dhoix_kb_text_ready(g_kb)) {
          // Отправка вопроса.
          processTextQuestion(g_kb.text);
          g_kb.active = false;
          g_screen = SC_AI_RESULT;
          setStatus("Думаю...");
          setResponse("");
        } else if (exitKb && g_kb.backRequested) {
          g_kb.backRequested = false;
          g_kb.active = false;
          g_screen = SC_AI_MODE;
        }
      }
      break;
    }
    case SC_AI_RESULT: {
      if (aPressed) { scrollResponse(2); g_lastActivity = now; }
      if (bPressed) { scrollResponse(-2); g_lastActivity = now; }
      if (cPressed) { g_screen = SC_MENU; g_lastActivity = now; }
      break;
    }
    case SC_CALC: {
      if (aPressed) {
        g_calcCursor = (g_calcCursor + 1) % CALC_KEY_COUNT;
        g_lastActivity = now;
      }
      if (bPressed) {
        g_calcCursor = (g_calcCursor - 1 + CALC_KEY_COUNT) % CALC_KEY_COUNT;
        g_lastActivity = now;
      }
      if (cPressed) {
        calcPressKey(g_calcCursor);
        g_lastActivity = now;
      }
      break;
    }
    case SC_TEST_LIST: {
      if (aPressed) { g_testSubject = (g_testSubject + 1) % DHOIX_TEST_SUBJECT_COUNT; g_lastActivity = now; }
      if (bPressed) { g_testSubject = (g_testSubject - 1 + DHOIX_TEST_SUBJECT_COUNT) % DHOIX_TEST_SUBJECT_COUNT; g_lastActivity = now; }
      if (cPressed) {
        const DhoixTestSubject* subj = dhoix_get_test_subject(g_testSubject);
        if (subj && subj->topicCount > 0) {
          g_testTopic = 0;
          g_testQ = 0;
          g_testSel = 0;
          g_testScore = 0;
          g_testTotal = subj->topics[0].count;
          g_testDone = 0;
          g_screen = SC_TEST_Q;
        }
        g_lastActivity = now;
      }
      break;
    }
    case SC_TEST_Q: {
      const DhoixTestQuestion* q = dhoix_get_question(g_testSubject, g_testTopic, g_testQ);
      if (!q) { g_screen = SC_TEST_LIST; break; }
      if (aPressed) {
        g_testSel = (g_testSel + 1) % q->optionCount;
        g_lastActivity = now;
      }
      if (bPressed) {
        g_testSel = (g_testSel - 1 + q->optionCount) % q->optionCount;
        g_lastActivity = now;
      }
      if (cPressed) {
        // Проверка ответа.
        bool correct = dhoix_check_answer(q, g_testSel);
        if (correct) g_testScore++;
        g_testDone++;
        g_screen = SC_TEST_RESULT;
        g_lastActivity = now;
      }
      break;
    }
    case SC_TEST_RESULT: {
      if (cPressed) {
        // Дальше.
        g_testQ++;
        const DhoixTestSubject* subj = dhoix_get_test_subject(g_testSubject);
        if (subj && g_testTopic < subj->topicCount) {
          const DhoixTestTopic& topic = subj->topics[g_testTopic];
          if (g_testQ >= topic.count) {
            // Тест закончен — показываем итог.
            setResponse(String("Тест окончен. ") + String(g_testScore) + "/" + String(g_testTotal));
            g_screen = SC_MENU;
          } else {
            g_testSel = 0;
            g_screen = SC_TEST_Q;
          }
        } else {
          g_screen = SC_MENU;
        }
        g_lastActivity = now;
      } else if (bPressed) {
        // Назад к вопросу (позволяет изменить ответ).
        g_screen = SC_TEST_Q;
        g_lastActivity = now;
      }
      break;
    }
    case SC_HISTORY: {
      if (aPressed) { scrollResponse(2); g_lastActivity = now; }
      if (bPressed) { scrollResponse(-2); g_lastActivity = now; }
      if (cPressed) {
        if (g_history.empty()) {
          g_screen = SC_MENU;
        } else {
          clearHistory();
          g_screen = SC_MENU;
        }
        g_lastActivity = now;
      }
      break;
    }
    case SC_SETTINGS: {
      if (aPressed) {
        g_aiMode = (g_aiMode + 1) % AI_MODE_COUNT;
        g_lastActivity = now;
      }
      if (bPressed) {
        g_aiMode = (g_aiMode - 1 + AI_MODE_COUNT) % AI_MODE_COUNT;
        g_lastActivity = now;
      }
      if (cPressed) { g_screen = SC_MENU; g_lastActivity = now; }
      break;
    }
    }

    // Энергосбережение.
    if (millis() - g_lastActivity > IDLE_SLEEP_MS) { enterSleep(); }
    break;
  }

  default:
    // ST_RECORDING / ST_SENDING — управляются блокирующими вызовами (не вызываются в DHOIX STUDY).
    break;
  }

  // Рендер текущего экрана (в IDLE).
  if (g_state == ST_IDLE) {
    drawCurrentScreen();
  }
}
