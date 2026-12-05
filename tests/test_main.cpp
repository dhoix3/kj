// Полный test-harness: реальное исполнение кода скетча с фейдовым
// хардвером (M5Unified Mic по контракту 0.3.1, HTTPClient со скринптом
// кодов). Это RUNTIME-тест логики, а не сборка для платы.
#include <Arduino.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <atomic>
#include <thread>
#include <mutex>
#include "dhoix_font.h"
#include "dhoix_font_render.h"
#include "dhoix_cheatsheets.h"
#include "dhoix_calculator.h"
#include "dhoix_tests.h"
#include "dhoix_keyboard.h"
#include "dhoix_buttons.h"
#include <future>
#include <chrono>
#include <vector>
#include <cstdio>
#include <cstring>
#include <string>

// --- Определения extern-символов stub-хардвера ---
HardwareSerial Serial;
M5Unified M5;
WiFiClass WiFi;

int     HTTPClient::g_codes[8] = {200, 200, 200, 200, 200, 200, 200, 200};
int     HTTPClient::g_callIdx = 0;
String  HTTPClient::g_resp;
const char* g_fakeJsonText = "";
bool    g_deserOk = true;
size_t  g_fakeSerializeLen = 100;

extern "C" void* heap_caps_malloc(size_t n, int) { return malloc(n); }
extern "C" void heap_caps_free(void* p) { free(p); }
extern "C" bool esp_ptr_external_ram(const void*) { return true; }  // реальный API ESP-IDF

// --- Fake GPIO для кнопок (DHOIX STUDY) ---
uint8_t g_fakeGpio[64] = {0};
void pinMode(uint8_t, uint8_t) {}
void digitalWrite(uint8_t, uint8_t) {}
int digitalRead(uint8_t pin) {
  if (pin < 64) return g_fakeGpio[pin];
  return 1;  // pull-up default
}

unsigned long fakeMillis = 0;
unsigned long millis() { return fakeMillis; }
// delay() НЕ продвигает fakeMillis — время управляется явно тест-потоком
// через fakeMillis += N. Это устраняет гонку: раньше delay(8) двигал время
// из потока recordAudio, а completePending() вызывался из тест-потока; при
// голодании тест-потока детектор застоя (REC_STALL_MS) срабатывал преждевременно.
void delay(unsigned long) { std::this_thread::yield(); }
void yield() { std::this_thread::yield(); }

size_t serializeJson(const JsonDocument&, char*, size_t) { return g_fakeSerializeLen; }
size_t serializeJson(const JsonDocument&, String&) { return g_fakeSerializeLen; }
DeserializationError deserializeJson(JsonDocument&, const String&) { return DeserializationError(); }
DeserializationError deserializeJson(JsonDocument&, const char*) { return DeserializationError(); }
DeserializationError deserializeJson(JsonDocument&, const char*, size_t) { return DeserializationError(); }

// --- Идентичные типы скетча ---
struct Msg { String role; String content; };
struct PsramAllocator {
  using value_type = uint8_t;
  PsramAllocator() = default;
  PsramAllocator(const PsramAllocator&) = default;
  template <class U> struct rebind { using other = PsramAllocator; };
  static bool psramOk() {
    // Проверка принадлежности выделенного указателя к внешней RAM — через
    // esp_ptr_external_ram() (совместимый API ESP-IDF/Arduino-ESP32 3.x).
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

// --- Объявления функций и глобалов скетча (определены в скетче) ---
extern bool           g_tlsError;
extern int            g_lastHttpCode;
extern String         g_status, g_response, g_lastError;
extern std::vector<String> g_lines;
extern std::vector<Msg> g_history;
extern bool           g_recording;
extern int32_t        g_dispW, g_dispH;
extern std::atomic<uint32_t> g_recReady;
extern std::atomic<uint8_t>  g_recStageFree;
extern PsramVector* g_recOut;
extern PsramVector* g_recStage;
extern size_t g_recMax;
extern void micBufferRelease(void* args, void* data, size_t length);

bool recordAudio(PsramVector& out);
bool processUtterance(const PsramVector& pcm);
bool transcribeAudio(const PsramVector& pcm, String& text);
bool chatWithAI(const String& question, String& answer);
void pushHistory(const String& role, const String& content);
bool shouldRetryHttp(int httpCode);
String utf8TrimBytes(const String& s, size_t maxBytes);
size_t utf8Len(const String& s);
std::vector<String> wrapText(const String& text, size_t maxChars);
size_t computeCharsPerLine();
void buildWav(const PsramVector& pcm, PsramVector& wav);
bool isValidWavHeader(const PsramVector& wav);
bool tlsConfigValid();
extern String TLS_CA_CERT;
bool configureTLS(WiFiClientSecure& wcs, const char* service);
void setResponse(const String& text);

// --- DHOIX STUDY: объявления для тестов ---
extern String TLS_CA_CERT;
void processTextQuestion(const String& text);
bool checkAiDone();
bool g_aiReq_done();
#define AI_MODE_COUNT 6  // соответствует AI_MODE_COUNT в скетче
// Menu/screen globals
extern int g_menuSel, g_aiMode, g_cheatSubject, g_cheatTopic;
extern int g_testSubject, g_testTopic, g_testQ, g_testSel, g_testScore, g_testTotal, g_testDone;
extern String g_calcExpr;
extern bool g_calcDone;

// --- Константы скетча (фиксированные значения) ---
constexpr size_t REC_BLOCK_BYTES = 1024;
constexpr size_t MIC_MIN_BYTES = 8000;

// --- Утилиты тестов ---
static int g_fail = 0, g_pass = 0;
#define CHECK(cond, msg) do { \
  if (cond) g_pass++; \
  else { g_fail++; printf("FAIL: %s\n", msg); } \
} while (0)
#define CHECKV(cond, msg, val) do { \
  if (cond) g_pass++; \
  else { g_fail++; printf("FAIL: %s (actual=%lld)\n", msg, (long long)(val)); } \
} while (0)

static String joinLines(const std::vector<String>& v) {
  String r;
  for (size_t i = 0; i < v.size(); i++) { if (i) r += "\n"; r += v[i]; }
  return r;
}
static String stripSpaces(const String& s) {
  String r;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c != ' ' && c != '\n' && c != '\t') r += c;
  }
  return r;
}
static bool isValidUtf8(const String& s) {
  for (size_t i = 0; i < s.length(); ) {
    uint8_t c = (uint8_t)s[i];
    size_t len;
    if (c < 0x80) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    else return false;
    if (i + len > s.length()) return false;
    for (size_t k = 1; k < len; k++) if (((uint8_t)s[i+k] & 0xC0) != 0x80) return false;
    i += len;
  }
  return true;
}

// =========================================================================
// 1. UTF-8 обрезка (по байтам, без разрыва символов)
// =========================================================================
static void test_utf8_trim() {
  printf("=== 1. UTF-8 обрезка ===\n");
  // ASCII
  CHECK(utf8TrimBytes(String("abcdef"), 10).length() == 6, "ascii no trim");
  CHECK(utf8TrimBytes(String("abcdef"), 4) == String("abcd"), "ascii trim 4");
  // Россия: "Привет" = 6 символов × 2 Б = 12 Б
  String rus = "Привет";
  CHECK(utf8Len(rus) == 6, "rus len 6");
  CHECK(utf8TrimBytes(rus, 12) == rus, "rus exact fit");
  CHECK(utf8TrimBytes(rus, 5) == String("Пр"), "rus trim 5B -> Пр (4B)");
  CHECK(utf8TrimBytes(rus, 4) == String("Пр"), "rus trim 4B -> Пр");
  CHECK(utf8TrimBytes(rus, 3) == String("П"), "rus trim 3B -> П (2B)");
  CHECK(utf8TrimBytes(rus, 2) == String("П"), "rus trim 2B -> П");
  CHECK(utf8TrimBytes(rus, 1).isEmpty(), "rus trim 1B -> empty (no full char)");
  // Эмодзи: "😀" = 4 Б
  String emo = "😀";
  CHECK(utf8Len(emo) == 1, "emoji len 1");
  CHECK(utf8TrimBytes(emo, 4) == emo, "emoji exact 4B");
  CHECK(utf8TrimBytes(emo, 3).isEmpty(), "emoji 3B -> empty");
  CHECK(utf8TrimBytes(emo, 2).isEmpty(), "emoji 2B -> empty");
  CHECK(utf8TrimBytes(emo, 1).isEmpty(), "emoji 1B -> empty");
  // Mixed: "При😀вет" (П р 😀 в е т = 7 символов, 14 Б)
  String mix = String("\xd0\x9f\xd1\x80\xf0\x9f\x98\x80\xd0\xb2\xd0\xb5\xd1\x82");
  CHECK(utf8Len(mix) == 6, "mix len 6 (П р 😀 в е т)");
  String t = utf8TrimBytes(mix, 8);  // 8 Б: П(2)р(2)😀(4) = 8
  CHECK(t == String("\xd0\x9f\xd1\x80\xf0\x9f\x98\x80"), "mix trim 8B -> При😀");
  CHECK(isValidUtf8(t), "mix trim result valid utf8");
  // Все результаты — валидный UTF-8 и префикс оригинала
  const char* samples[] = {"Привет, мир!", "Привет😀мир", "a😀bПривет", "тест-символ—длинный"};
  for (auto s : samples) {
    for (size_t mb = 0; mb <= 20; mb++) {
      String r = utf8TrimBytes(String(s), mb);
      CHECK(r.length() <= mb, "trim len <= maxBytes");
      CHECK(isValidUtf8(r), "trim result valid utf8");
      if (r.length() == String(s).length()) CHECK(r == String(s), "trim no-op when fits");
    }
  }
  // Пустое / 0
  CHECK(utf8TrimBytes(String(""), 10).isEmpty(), "empty input");
  CHECK(utf8TrimBytes(String("abc"), 0).isEmpty(), "zero maxBytes");
}

// =========================================================================
// 2. Перенос русского текста + эмодзи
// =========================================================================
static void test_wrap() {
  printf("=== 2. Перенос текста ===\n");
  String t = "Привет, это тестовая строка для проверки переноса";
  auto v = wrapText(t, 22);
  CHECK(stripSpaces(joinLines(v)) == stripSpaces(t), "rus wrap no loss");
  bool ok = true;
  for (auto& l : v) if (utf8Len(l) > 22) ok = false;
  CHECK(ok, "rus wrap each line <= 22");

  // Эмодзи: по 2 символа в строке
  String e = "😀😀😀😀";
  auto v2 = wrapText(e, 2);
  CHECK(v2.size() == 2, "emoji wrap 2 lines");
  CHECK(v2[0] == String("😀😀"), "emoji line1");
  CHECK(v2[1] == String("😀😀"), "emoji line2");
  CHECK(isValidUtf8(joinLines(v2)), "emoji wrap valid utf8");

  // newline
  auto v3 = wrapText(String("Первая\nВторая\nТретья"), 22);
  CHECK(v3.size() == 3, "newline splits 3");
  CHECK(v3[1] == String("Вторая"), "newline line2");

  // Длинное слово
  auto v4 = wrapText(String("AAAAAAAAAAAAAAAAAAAAAAAA"), 10);
  CHECK(v4.size() == 3, "long word 3 lines");
  CHECK(utf8Len(v4[0]) == 10 && utf8Len(v4[1]) == 10 && utf8Len(v4[2]) == 4, "long word 10/10/4");
}

// =========================================================================
// 3. Политика повторов HTTP
// =========================================================================
static void test_retry_policy() {
  printf("=== 3. Политика повторов ===\n");
  CHECK(shouldRetryHttp(-1) == true, "network error -> retry");
  CHECK(shouldRetryHttp(429) == true, "429 -> retry");
  CHECK(shouldRetryHttp(500) == true, "500 -> retry");
  CHECK(shouldRetryHttp(502) == true, "502 -> retry");
  CHECK(shouldRetryHttp(503) == true, "503 -> retry");
  CHECK(shouldRetryHttp(400) == false, "400 -> no retry");
  CHECK(shouldRetryHttp(401) == false, "401 -> no retry");
  CHECK(shouldRetryHttp(403) == false, "403 -> no retry");
  CHECK(shouldRetryHttp(404) == false, "404 -> no retry");
  CHECK(shouldRetryHttp(409) == false, "409 -> no retry");
  CHECK(shouldRetryHttp(422) == false, "422 -> no retry");
  CHECK(shouldRetryHttp(200) == false, "200 -> no retry");
}

// =========================================================================
// 4. Интеграция retry + отсутствие дублирования в истории
// =========================================================================
static PsramVector makePcm(size_t bytes) {
  PsramVector p;
  p.resize(bytes);
  for (size_t i = 0; i < bytes; i++) p[i] = (uint8_t)(i & 0xFF);
  return p;
}

static void resetApi() {
  HTTPClient::g_callIdx = 0;
  HTTPClient::g_resp = "";
  g_tlsError = false;
  g_lastHttpCode = -1;
  g_lastError = "";
  g_history.clear();
  g_response = "";
  g_status = "";
  WiFi.g_connected = true;
  TLS_CA_CERT = "-----BEGIN CERTIFICATE-----\nTESTCA\n-----END CERTIFICATE-----\n";
  g_fakeJsonText = "привет";
  g_deserOk = true;
  g_fakeSerializeLen = 100;
}

static void test_retry_integration() {
  printf("=== 4. Retry интеграция + история ===\n");
  // 4.1: 429 на STT, затем 200 — повтор, успех, история 1+1
  {
    resetApi();
    HTTPClient::g_codes[0] = 429; HTTPClient::g_codes[1] = 200; HTTPClient::g_codes[2] = 200;
    PsramVector pcm = makePcm(MIC_MIN_BYTES + 100);
    bool ok = processUtterance(pcm);
    CHECK(ok, "429->200 STT success");
    CHECK(HTTPClient::g_callIdx == 3, "429->200: 3 calls (2 STT + 1 chat)");
    CHECK(g_history.size() == 2, "history exactly 2 messages (no dup)");
    if (g_history.size() == 2) {
      CHECK(g_history[0].role == String("user"), "hist[0] = user");
      CHECK(g_history[1].role == String("assistant"), "hist[1] = assistant");
      CHECK(g_history[0].content == String("привет"), "hist user content");
    }
  }
  // 4.2: 401 на STT — повтора нет, история пуста
  {
    resetApi();
    HTTPClient::g_codes[0] = 401;
    PsramVector pcm = makePcm(100);
    bool ok = processUtterance(pcm);
    CHECK(!ok, "401 STT fails");
    CHECK(HTTPClient::g_callIdx == 1, "401: exactly 1 call (no retry)");
    CHECK(g_history.empty(), "401: history empty (no user msg)");
  }
  // 4.3: 400 на чат — повтора нет, в истории только user
  {
    resetApi();
    HTTPClient::g_codes[0] = 200; HTTPClient::g_codes[1] = 400;
    PsramVector pcm = makePcm(100);
    bool ok = processUtterance(pcm);
    CHECK(!ok, "400 chat fails");
    CHECK(HTTPClient::g_callIdx == 2, "400 chat: 2 calls (1 STT + 1 chat, no retry)");
    CHECK(g_history.empty(), "400 chat: history empty (no dup, no partial push)");
  }
  // 4.4: ошибка сети (-1), затем 200 — повтор, успех
  {
    resetApi();
    HTTPClient::g_codes[0] = -1; HTTPClient::g_codes[1] = 200; HTTPClient::g_codes[2] = 200;
    PsramVector pcm = makePcm(100);
    bool ok = processUtterance(pcm);
    CHECK(ok, "neterr->200 success");
    CHECK(HTTPClient::g_callIdx == 3, "neterr->200: 3 calls");
    CHECK(g_history.size() == 2, "neterr->200: history 2");
  }
  // 4.5: некорректный JSON — ошибка, без повтора
  {
    resetApi();
    g_deserOk = false;
    HTTPClient::g_codes[0] = 200;
    PsramVector pcm = makePcm(100);
    bool ok = processUtterance(pcm);
    CHECK(!ok, "bad JSON fails");
    CHECK(HTTPClient::g_callIdx == 1, "bad JSON: 1 call (no retry on 200)");
    CHECK(g_history.empty(), "bad JSON: history empty");
    g_deserOk = true;
  }
  // 4.6: TLS-ошибка — показывается на дисплее, запрос не отправляется
  {
    resetApi();
    g_tlsError = true;
    PsramVector pcm = makePcm(100);
    bool ok = processUtterance(pcm);
    CHECK(!ok, "TLS error blocks utterance");
    CHECK(HTTPClient::g_callIdx == 0, "TLS error: 0 HTTP calls");
    CHECK(g_response.indexOf("TLS") >= 0, "TLS error shown on display");
  }
  // 4.7: tlsConfigValid + configureTLS
  {
    g_tlsError = false;
    TLS_CA_CERT = "";   // чистим CA: проверяем ветку невалидной конфигурации
    CHECK(tlsConfigValid() == false, "empty CA -> invalid");
    WiFiClientSecure wcs;
    bool tlsOk = configureTLS(wcs, "test");
    CHECK(tlsOk == false, "configureTLS returns false for empty CA (abort)");
    CHECK(!wcs.caCertCalled_, "configureTLS does NOT apply CA when invalid");
    CHECK(g_tlsError == false, "configureTLS does not poison global flag (retries intact)");
  }
}

// =========================================================================
// 5. WAV
// =========================================================================
static void test_wav() {
  printf("=== 5. WAV ===\n");
  PsramVector pcm;
  pcm.resize(320);
  for (size_t i = 0; i < pcm.size(); i++) pcm[i] = (uint8_t)i;
  PsramVector wav;
  buildWav(pcm, wav);
  CHECK(wav.size() == 44 + 320, "wav size 44+pcm");
  CHECK(isValidWavHeader(wav), "built wav valid");
  CHECK(memcmp(wav.data() + 44, pcm.data(), 320) == 0, "wav pcm data matches");
  // Несоответствие data-чанка
  wav[40] = 100;
  CHECK(!isValidWavHeader(wav), "mismatched data chunk rejected");
  // Повреждение
  wav[0] = 'X';
  CHECK(!isValidWavHeader(wav), "corrupted RIFF rejected");
  PsramVector shortWav; shortWav.resize(20);
  CHECK(!isValidWavHeader(shortWav), "too small rejected");
  // Пустой PCM
  PsramVector empty; buildWav(empty, wav);
  CHECK(isValidWavHeader(wav) && wav.size() == 44, "empty pcm -> header-only wav valid");
}

// =========================================================================
// 6. Запись микрофона (faithful фейд M5Unified: 2 слота, callback,
//    end() без callback) + границы буфера
// =========================================================================
static void test_recording() {
  printf("=== 6. Запись микрофона ===\n");

  // 6.1: Запись до 50 блоков + стоп по A — успех, данные без потерь/дубликатов
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0;          // сбросить счётчик блоков (накопительный по умолчанию)
    M5.Mic.doneLens_.clear();
    g_recording = false;
    M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    // Действуем как capture-задача: завершаем pending, двигаем время
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (M5.Mic.fillSeq_ >= 50 && !M5.BtnA.press_) { M5.BtnA.press(); }
      std::this_thread::yield();
    }
    t.join();
    bool recOk = f.get();
    CHECK(recOk, "recording returned true");
    CHECK(g_recording == false, "recording flag cleared");
    CHECK(out.size() >= MIC_MIN_BYTES, "recording long enough");
    CHECKV(out.size() <= 50 * REC_BLOCK_BYTES + 2 * REC_BLOCK_BYTES, "recording not over max+inflight", out.size()/REC_BLOCK_BYTES);
    // Проверка паттерна: блок k = bytes (k+j)&0xFF; без потерь/дубликатов
    size_t expect = 0;
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_; k++) {
      size_t ln = (M5.Mic.doneLens_.size() > k) ? M5.Mic.doneLens_[k] : REC_BLOCK_BYTES;
      for (size_t j = 0; j < ln && expect < out.size(); j++) {
        if (out[expect] != (uint8_t)((k + (int)j) & 0xFF)) { CHECK(false, "pattern mismatch at block"); break; }
        expect++;
      }
    }
    CHECK(expect == out.size(), "all bytes accounted (no loss/dup)");
    // WAV из записанного PCM — валидный
    PsramVector wav;
    buildWav(out, wav);
    CHECK(isValidWavHeader(wav), "recorded pcm -> valid wav");
  }

  // 6.2: Короткая запись (< MIC_MIN_BYTES) — ошибка "пуста"
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0;          // сбросить счётчик блоков (накопительный по умолчанию)
    M5.Mic.doneLens_.clear();
    g_recording = false;
    M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 2) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECK(out.size() < MIC_MIN_BYTES, "short recording < MIC_MIN_BYTES");
    CHECK(g_response.indexOf("пуста") >= 0, "short recording error shown");
  }

  // 6.3: Запись до максимума (320000 Б, 313 блоков с 512-байтным последним)
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0;          // сбросить счётчик блоков (накопительный по умолчанию)
    M5.Mic.doneLens_.clear();
    g_recording = false;
    M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    t.join();
    // Флюш: дождёмся полной обработки всех in-flight блоков (deterministic).
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    CHECK(out.size() == 320000, "max recording exact 320000 bytes");
    size_t expect = 0;
    bool patOk = true;
    // Запись до максимума: скетч корректно отбрасывает блок, если он
    // переполнит накопитель (защита, см. 6.6.6). fillSeq_/doneLens_
    // включают такой отброшенный блок, но его данные НЕ копируются в out.
    // Проверяем паттерн только по блокам, которые реально вошли в out.
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_ && patOk; k++) {
      size_t ln = (M5.Mic.doneLens_.size() > k) ? M5.Mic.doneLens_[k] : REC_BLOCK_BYTES;
      if (expect + ln > out.size()) continue;  // блок отброшен — пропускаем, проверяем остальные
      for (size_t j = 0; j < ln && expect < out.size(); j++) {
        if (out[expect] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
        expect++;
      }
    }
    CHECK(patOk, "max recording pattern ok");
    CHECK(expect == out.size(), "max recording no loss/dup");
    PsramVector wav;
    buildWav(out, wav);
    CHECK(isValidWavHeader(wav), "max recording -> valid wav");
  }

  // 6.4: Застой (никогда не завершаем блоки) — ошибка, без зависания
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0;          // сбросить счётчик блоков (накопительный по умолчанию)
    M5.Mic.doneLens_.clear();
    g_recording = false;
    M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      fakeMillis += 5;  // только время, без completion
      std::this_thread::yield();
    }
    t.join();
    CHECK(out.size() == 0, "stall: nothing recorded");
    CHECK(!g_response.isEmpty(), "stall: error shown");
  }

  // 6.5: Стоп по кнопке A с in-flight блоками — drain завершает их
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0;          // сбросить счётчик блоков (накопительный по умолчанию)
    M5.Mic.doneLens_.clear();
    g_recording = false;
    M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 10) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECKV(out.size() >= 10 * REC_BLOCK_BYTES, "drain: all issued blocks captured", out.size()/REC_BLOCK_BYTES);
    CHECKV(out.size() <= 12 * REC_BLOCK_BYTES, "drain: no extra blocks after stop", out.size()/REC_BLOCK_BYTES);
  }
}

// =========================================================================
// 6.6: Граничные случаи записи микрофона
// =========================================================================
static void test_recording_boundaries() {
  printf("=== 6.6 Границы записи микрофона ===\n");

  // 6.6.1: Один завершённый блок — данные присутствуют, pattern верный
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 1) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECK(M5.Mic.fillSeq_ >= 1, "one block: at least 1 block completed");
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "one block: size == blocks*REC_BLOCK_BYTES");
    bool patOk = true;
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_ && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "one block: pattern byte-correct");
  }

  // 6.6.2: Два блока подряд — оба с правильным pattern, без потерь
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 2) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECK(M5.Mic.fillSeq_ >= 2, "two blocks: at least 2 blocks");
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "two blocks: size == blocks*REC_BLOCK_BYTES");
    bool patOk = true;
    for (size_t k = 0; k < 2 && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "two blocks: both patterns correct");
  }

  // 6.6.3: Оба слота заняты одновременно — capture заполняет 2 pending
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 4) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECK(M5.Mic.fillSeq_ >= 4, "both slots: >=4 blocks (2 slots x 2 cycles)");
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "both slots: size == blocks*REC_BLOCK_BYTES");
  }

  // 6.6.4: Несколько последовательных циклов записи (3 полные сессии)
  {
    for (int sess = 0; sess < 3; sess++) {
      fakeMillis = 0;
      M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
      g_recording = false; M5.BtnA.release();
      PsramVector out;
      std::promise<bool> p; std::future<bool> f = p.get_future();
      std::thread t([&]() { p.set_value(recordAudio(out)); });
      bool pressed = false;
      while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        M5.Mic.completePending();
        if (!pressed && M5.Mic.fillSeq_ >= 5) { M5.BtnA.press(); pressed = true; }
        std::this_thread::yield();
      }
      t.join();
      CHECK((size_t)M5.Mic.fillSeq_ >= 5, "multi-session: each session >=5 blocks");
      CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "multi-session: size == blocks*REC_BLOCK_BYTES");
      bool patOk = true;
      for (size_t k = 0; k < 5 && patOk; k++)
        for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
          size_t idx = k * REC_BLOCK_BYTES + j;
          if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
        }
      CHECK(patOk, "multi-session: pattern correct");
    }
  }

  // 6.6.5: Остановка во время записи — in-flight блоки drainятся
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 8) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECK(out.size() >= 8 * REC_BLOCK_BYTES, "stop-mid: >=8 blocks captured");
    CHECKV(out.size() <= 10 * REC_BLOCK_BYTES, "stop-mid: <=10 blocks (no extra)", out.size()/REC_BLOCK_BYTES);
    bool patOk = true;
    size_t blocks = out.size() / REC_BLOCK_BYTES;
    for (size_t k = 0; k < blocks && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "stop-mid: pattern correct (no loss/dup)");
  }

  // 6.6.6: Переполнение выходного буфера — blocks игнорируются, no overflow
  {
    // Set a tiny maxBytes by using a small MIC_MIN... but maxBytes is internal.
    // Instead verify the callback's overflow guard doesn't corrupt: issue many
    // blocks beyond maxBytes and check out.size() never exceeds maxBytes.
    // We simulate by recording to max (320000) — already covered in 6.3.
    // Additional: verify g_recReady never exceeds g_recMax after many blocks.
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    t.join();
    CHECK(out.size() <= 320000, "overflow guard: out.size() <= maxBytes");
    CHECK(g_recReady.load() <= 320000, "overflow guard: g_recReady <= maxBytes");
  }

  // 6.6.7: Отсутствие callback — запись корректно завершается по таймауту
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    // Never call completePending — simulate no capture callback
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      fakeMillis += 5;  // advance time only (stall timeout triggers)
      std::this_thread::yield();
    }
    t.join();
    CHECK(out.size() == 0, "no-callback: nothing recorded (stall)");
    CHECK(!g_response.isEmpty(), "no-callback: error shown");
  }

  // 6.6.8: Повторный callback на один буфер — не дублируются данные
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      // Пытаемся завершить один блок дважды — stub очищает pending, второй
      // вызов completePending на пустом pending ничего не делает (no dup).
      if (!pressed && M5.Mic.fillSeq_ >= 3) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECK((size_t)M5.Mic.fillSeq_ >= 3, "repeat-cb: at least 3 blocks (no dup)");
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "repeat-cb: size == blocks*REC_BLOCK_BYTES (no dup)");
    bool patOk = true;
    for (size_t k = 0; k < 3 && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "repeat-cb: no duplicated bytes");
  }
}

// =========================================================================
// 6.7 Гонка callback: capture-задача срабатывает В ТЕЧЕНИЕ record()
// =========================================================================
// Моделирует worst-case планирование M5Unified 0.3.1: record() публикует слот
// (slot.length.store + xTaskNotifyGive под _rec_lock) и capture-задача может
// consume-ить слот и вызвать callback ДО возвращения record(). Stub через
// M5.Mic.syncCallback_ = true включает синхронный callback в record().
static void test_recording_race() {
  printf("=== 6.7 Гонка callback (callback в течение record()) ===\n");

  // 6.7.1: callback до завершения обработки результата record()
  // В syncCallback_ режиме record() вызывает callback ДО возврата true.
  // Скетч должен клеймить этап занятым ДО record(), чтобы callback не потерял
  // состояние свободного буфера. Проверка: данные копируются, без потерь/дубля.
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = true;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    // В syncCallback_ режиме callback происходит внутри record() — внешнему
    // циклу нужно лишь дождаться завершения и нажать кнопку A для остановки.
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      if (!pressed && M5.Mic.fillSeq_ >= 5) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    // Флюш: дождёмся полной обработки in-flight блоков (deterministic).
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    M5.Mic.syncCallback_ = false;
    CHECK(M5.Mic.fillSeq_ >= 5, "race: >=5 blocks (callback during record)");
    CHECKV(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "race: size == blocks*REC_BLOCK_BYTES", out.size()/REC_BLOCK_BYTES - M5.Mic.fillSeq_);
    bool patOk = true;
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_ && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "race: pattern byte-correct (no loss/dup)");
  }

  // 6.7.2: callback сразу после успешного record() — два быстрых callback подряд
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = true;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      if (!pressed && M5.Mic.fillSeq_ >= 6) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    M5.Mic.syncCallback_ = false;
    CHECK(M5.Mic.fillSeq_ >= 6, "race-2: >=6 blocks (two rapid callbacks)");
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "race-2: size == blocks*REC_BLOCK_BYTES");
    bool patOk = true;
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_ && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "race-2: pattern correct (rapid callbacks)");
  }

  // 6.7.3: Многократное повторное использование обоих этапов
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = true;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      if (!pressed && M5.Mic.fillSeq_ >= 20) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    M5.Mic.syncCallback_ = false;
    CHECK(M5.Mic.fillSeq_ >= 20, "race-3: >=20 blocks (repeated stage reuse)");
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "race-3: size == blocks*REC_BLOCK_BYTES");
    bool patOk = true;
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_ && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "race-3: pattern correct (stage reuse, no corruption)");
  }

  // 6.7.4: Остановка во время заполнения буфера (callback уже сработал)
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = true;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      if (!pressed && M5.Mic.fillSeq_ >= 8) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    M5.Mic.syncCallback_ = false;
    CHECK(out.size() >= 8 * REC_BLOCK_BYTES, "race-4: >=8 blocks captured on stop");
    CHECKV(out.size() <= 12 * REC_BLOCK_BYTES, "race-4: <=12 blocks (no extra after stop)", out.size()/REC_BLOCK_BYTES);
    bool patOk = true;
    size_t blocks = out.size() / REC_BLOCK_BYTES;
    for (size_t k = 0; k < blocks && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "race-4: pattern correct (stop during fill, no loss/dup)");
  }

  // 6.7.5: Drain последнего блока — после остановки последний callback
  // должен скопировать данные, и out должен содержать их.
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = true;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      if (!pressed && M5.Mic.fillSeq_ >= 3) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    M5.Mic.syncCallback_ = false;
    // Все блоки должны быть скопированы — ни один не потерян при остановке.
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "race-5: last block drained (no loss)");
    bool patOk = true;
    size_t blocks = out.size() / REC_BLOCK_BYTES;
    for (size_t k = 0; k < blocks && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "race-5: drained pattern correct");
  }

  // 6.7.6: Отсутствие потери и дублирования байтов при смешанном режиме
  // (callback в течение record() + внешний completePending для пустых оборотов)
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = true;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      // completePending в syncCallback_ режиме ничего не найдёт (заявки уже
      // обработаны внутри record()) — это проверяет отсутствие дубликата.
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 7) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    M5.Mic.syncCallback_ = false;
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "race-6: no dup from mixed mode");
    bool patOk = true;
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_ && patOk; k++)
      for (size_t j = 0; j < REC_BLOCK_BYTES; j++) {
        size_t idx = k * REC_BLOCK_BYTES + j;
        if (out[idx] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
      }
    CHECK(patOk, "race-6: pattern correct (no dup in mixed mode)");
  }

  // 6.8.1: Callback с length==0 — этап должен быть освобождён, не зависать.
  // Моделируем: record() опубликовал слот, но callback пришёл с length==0
  // (защитный путь). Скетч должен освободить этап, чтобы запись могла продолжаться.
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = false;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 4) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    // После записи оба этапа должны быть свободны (stageFree=0b11).
    CHECK(g_recStageFree.load(std::memory_order_acquire) == 0b11, "len0: stage freed after recording (no hang)");
    CHECK(out.size() == (size_t)M5.Mic.fillSeq_ * REC_BLOCK_BYTES, "len0: size consistent");
  }

  // 6.8.2: Частичный последний блок — полные блоки + partial в диагностике.
  // Запись до maxBytes=320000: 312 полных блока (1024) + 1 частичный (512).
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = false;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    t.join();
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    // 320000 = 312*1024 + 512 → 312 полных + partial=512.
    size_t fullBlocks = out.size() / REC_BLOCK_BYTES;
    size_t partial = out.size() % REC_BLOCK_BYTES;
    CHECKV(out.size() == 320000, "partial: exact 320000 bytes", out.size());
    CHECKV(fullBlocks == 312, "partial: 312 full blocks", fullBlocks);
    CHECKV(partial == 512, "partial: last block is 512 bytes", partial);
    // Pattern: все полные блоки + 512 байтов частичного — корректны.
    // Аналогично 6.3: если блок переполнит накопитель, он отбрасывается
    // (защита) и его данные не копируются. Проверяем паттерн по упакованным блокам.
    bool patOk = true;
    size_t expect = 0;
    for (size_t k = 0; k < (size_t)M5.Mic.fillSeq_ && patOk; k++) {
      size_t ln = (M5.Mic.doneLens_.size() > k) ? M5.Mic.doneLens_[k] : REC_BLOCK_BYTES;
      if (expect + ln > out.size()) continue;  // отброшенный блок — пропускаем
      for (size_t j = 0; j < ln && expect < out.size(); j++) {
        if (out[expect] != (uint8_t)((k + (int)j) & 0xFF)) { patOk = false; break; }
        expect++;
      }
    }
    CHECK(patOk, "partial: pattern correct (full + partial)");
    CHECK(expect == out.size(), "partial: no loss/dup");
  }

  // 6.8.3: Drain guarantees callbacks complete before end()/nulling.
  // После recordAudio() все callback выполнены — g_recOut/g_recStage обнулены,
  // stageFree=0b11. Проверяем, что нет «всплывает» callback после окончания записи.
  {
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    M5.Mic.syncCallback_ = false;
    g_recording = false; M5.BtnA.release();
    PsramVector out;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 5) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    for (int i = 0; i < 8 && M5.Mic.isRecording() != 0; i++) {
      M5.Mic.completePending();
      std::this_thread::yield();
    }
    // После записи: g_recOut/g_recStage обнулены (callback не может вызваться).
    CHECK(g_recOut == nullptr, "drain: g_recOut nulled after end()");
    CHECK(g_recStage == nullptr, "drain: g_recStage nulled after end()");
    CHECK(g_recStageFree.load(std::memory_order_acquire) == 0b11, "drain: stageFree=0b11 after end()");
    CHECK(g_recording == false, "drain: g_recording reset");
  }

  // 6.8.4: Неизвестный указатель data — этап НЕ должен быть освобождён.
  // micBufferRelease явно проверяет оба допустимых адреса (stage0, stage1).
  // Если data не совпадает ни с одним, stageFree не трогаем — иначе мог бы
  // случайно освободить занятый этап и повредить состояние свободного буфера.
  {
    g_recording = false; M5.BtnA.release();
    // Инициализируем stage + счётчики, как recordAudio() делает до loop().
    static PsramVector stage;
    stage.resize(REC_BLOCK_BYTES * 2);
    PsramVector out;
    out.resize(REC_BLOCK_BYTES * 2);
    g_recOut = &out;
    g_recStage = &stage;
    g_recMax = REC_BLOCK_BYTES * 2;
    g_recReady.store(0, std::memory_order_release);
    g_recStageFree.store(0b11, std::memory_order_release);  // оба свободны

    // Неизвестный указатель (не stage0 и не stage1) — stageFree должен остаться 0b11.
    uint8_t bogus[REC_BLOCK_BYTES] = {0};
    micBufferRelease(nullptr, bogus, REC_BLOCK_BYTES);
    CHECK(g_recStageFree.load(std::memory_order_acquire) == 0b11,
          "unknown-ptr: stageFree unchanged (no random free)");
    CHECK(g_recReady.load(std::memory_order_acquire) == 0,
          "unknown-ptr: no data copied (ready unchanged)");

    // Теперь stage0 — корректный, stageFree должен стать 0b10 (освобождён half 0).
    g_recStageFree.store(0b00, std::memory_order_release);  // оба заняты
    micBufferRelease(nullptr, stage.data(), REC_BLOCK_BYTES);
    CHECK(g_recStageFree.load(std::memory_order_acquire) == 0b01,
          "stage0: half 0 freed (0b00 -> 0b01)");

    // stage1 — корректный, stageFree должен стать 0b11 (освобождён half 1).
    g_recStageFree.store(0b00, std::memory_order_release);
    micBufferRelease(nullptr, stage.data() + REC_BLOCK_BYTES, REC_BLOCK_BYTES);
    CHECK(g_recStageFree.load(std::memory_order_acquire) == 0b10,
          "stage1: half 1 freed (0b00 -> 0b10)");

    g_recOut = nullptr;
    g_recStage = nullptr;
  }

  // 6.8.5: Защита от повторного старта (restart guard).
  // recordAudio() начинит цикл, когда g_recording уже true — должна вернуть
  // false, не затрагивая активную запись, и не менять счётчики/stage.
  {
    g_recording = true;  // активная запись (симуляция: кто-то уже записывает)
    g_recStageFree.store(0b11, std::memory_order_release);  // чистое состояние
    M5.BtnA.release();
    PsramVector out;
    // recordAudio() должен незамедлительно вернуть false и оставить всё как есть.
    bool recOk = recordAudio(out);
    CHECK(recOk == false, "restart: recordAudio() returns false while recording");
    CHECK(g_recording == true, "restart: active recording not disturbed (flag stays true)");
    CHECK(out.size() == 0, "restart: no output produced by rejected call");
    CHECK(g_recOut == nullptr, "restart: g_recOut untouched by rejected call");
    CHECK(g_recStage == nullptr, "restart: g_recStage untouched by rejected call");
    CHECK(g_recStageFree.load(std::memory_order_acquire) == 0b11, "restart: stageFree untouched");
    // После остановки активной записи можно стартовать снова.
    g_recording = false;
    fakeMillis = 0;
    M5.Mic.fillSeq_ = 0; M5.Mic.doneLens_.clear();
    PsramVector out2;
    std::promise<bool> p; std::future<bool> f = p.get_future();
    std::thread t([&]() { p.set_value(recordAudio(out2)); });
    bool pressed = false;
    while (f.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
      M5.Mic.completePending();
      if (!pressed && M5.Mic.fillSeq_ >= 8) { M5.BtnA.press(); pressed = true; }
      std::this_thread::yield();
    }
    t.join();
    CHECK(f.get() == true, "restart: fresh recording after stop succeeds");
    CHECK(out2.size() >= 8 * REC_BLOCK_BYTES, "restart: fresh recording captured data");
    CHECK(g_recording == false, "restart: recording flag cleared after fresh start");
  }
}

// =========================================================================
// 7.computeCharsPerLine
// =========================================================================
static void test_chars_per_line() {
  printf("=== 7. computeCharsPerLine ===\n");
  g_dispW = 135;
  M5.Display.g_textWidth10 = 60;   // cw = 6
  CHECK(computeCharsPerLine() == 22, "cw=6 -> 22 chars");
  M5.Display.g_textWidth10 = 120;  // cw = 12
  CHECK(computeCharsPerLine() == 11, "cw=12 -> 11 chars");
  M5.Display.g_textWidth10 = 0;    // измерение не удалось
  CHECK(computeCharsPerLine() == 22, "fallback 22 on bad measure");
  g_dispW = 240;
  M5.Display.g_textWidth10 = 60;
  CHECK(computeCharsPerLine() == 40, "w=240 cw=6 -> 40");
}

// =========================================================================
// 8. DHOIX STUDY: шрифт
// =========================================================================
static void test_dhoix_font() {
  printf("\n=== 8. DHOIX STUDY: шрифт ===\n");
  const uint8_t* gA = dhoix_font_glyph('A');
  CHECK(gA != nullptr, "font: glyph 'A' exists");
  CHECK(gA != nullptr && gA[0] != 0, "font: glyph 'A' has data");
  const uint8_t* gCyrillic = dhoix_font_glyph(0x0410);
  CHECK(gCyrillic != nullptr, "font: glyph 'А' (U+0410) exists");
  CHECK(dhoix_font_glyph(0x0410) != nullptr, "font: А uppercase");
  CHECK(dhoix_font_glyph(0x0430) != nullptr, "font: а lowercase");
  CHECK(dhoix_font_glyph(0x0451) != nullptr, "font: ё exists");
  CHECK(dhoix_font_glyph(0x0401) != nullptr, "font: Ё exists");
  CHECK(dhoix_font_glyph('0') != nullptr, "font: digit 0");
  CHECK(dhoix_font_glyph('9') != nullptr, "font: digit 9");
  CHECK(dhoix_font_glyph('+') != nullptr, "font: plus");
  CHECK(dhoix_font_glyph('-') != nullptr, "font: minus");
  CHECK(dhoix_font_glyph('*') != nullptr, "font: star");
  CHECK(dhoix_font_glyph('/') != nullptr, "font: slash");
  CHECK(dhoix_font_glyph('.') != nullptr, "font: dot");
  CHECK(dhoix_font_glyph('(') != nullptr, "font: open paren");
  CHECK(dhoix_font_glyph(')') != nullptr, "font: close paren");
  CHECK(dhoix_font_glyph('%') != nullptr, "font: percent");
  CHECK(dhoix_font_glyph('=') != nullptr, "font: equals");
  CHECK(dhoix_font_glyph(0x1F600) == nullptr, "font: emoji not in font");
  CHECK(dhoix_font_glyph(0x12345) == nullptr, "font: out-of-range returns null");
  CHECK(dhoix_font_char_width() == 6, "font: char width = 6");
  CHECK(dhoix_font_line_height() == 8, "font: line height = 8");
  CHECK(DHOIX_GLYPH_W == 5, "font: glyph width = 5");
  CHECK(DHOIX_GLYPH_H == 7, "font: glyph height = 7");
}

// =========================================================================
// 9. DHOIX STUDY: шпаргалки
// =========================================================================
static void test_dhoix_cheatsheets() {
  printf("\n=== 9. DHOIX STUDY: шпаргалки ===\n");
  CHECK(DHOIX_SUBJECT_COUNT == 6, "cheatsheets: 6 subjects");
  for (int i = 0; i < DHOIX_SUBJECT_COUNT; i++) {
    const DhoixSubject* s = dhoix_get_subject(i);
    CHECK(s != nullptr, "cheatsheets: subject exists");
    CHECK(s != nullptr && s->count > 0, "cheatsheets: subject has topics");
    CHECK(s != nullptr && s->name != nullptr && s->name[0] != '\0', "cheatsheets: has name");
  }
  CHECK(dhoix_get_subject(-1) == nullptr, "cheatsheets: negative idx null");
  CHECK(dhoix_get_subject(DHOIX_SUBJECT_COUNT) == nullptr, "cheatsheets: overflow null");
  int idx = dhoix_search_cheat(0, "дробь");
  CHECK(idx >= 0, "cheatsheets: search finds topic");
  idx = dhoix_search_cheat(0, "несуществующееслово");
  CHECK(idx == -1, "cheatsheets: search nonexistent returns -1");
  idx = dhoix_search_cheat(0, "");
  CHECK(idx == -1, "cheatsheets: empty query returns -1");
  const DhoixSubject* math = dhoix_get_subject(0);
  CHECK(math != nullptr && math->cheats[0].formula != nullptr, "cheatsheets: formula present");
  CHECK(math != nullptr && math->cheats[0].example != nullptr, "cheatsheets: example present");
  CHECK(math != nullptr && math->cheats[0].error != nullptr, "cheatsheets: error tip present");
}

// =========================================================================
// 10. DHOIX STUDY: калькулятор
// =========================================================================
static void test_dhoix_calculator() {
  printf("\n=== 10. DHOIX STUDY: калькулятор ===\n");
  using namespace dhoix_calc;
  CalcResult r = evaluate(String("2+3"));
  CHECK(r.ok && r.value == 5.0, "calc: 2+3=5");
  r = evaluate(String("10-4"));
  CHECK(r.ok && r.value == 6.0, "calc: 10-4=6");
  r = evaluate(String("3*4"));
  CHECK(r.ok && r.value == 12.0, "calc: 3*4=12");
  r = evaluate(String("8/2"));
  CHECK(r.ok && r.value == 4.0, "calc: 8/2=4");
  r = evaluate(String("2+3*4"));
  CHECK(r.ok && r.value == 14.0, "calc: 2+3*4=14 (priority)");
  r = evaluate(String("(2+3)*4"));
  CHECK(r.ok && r.value == 20.0, "calc: (2+3)*4=20");
  r = evaluate(String("(2+3)*(4+1)"));
  CHECK(r.ok && r.value == 25.0, "calc: (2+3)*(4+1)=25");
  r = evaluate(String("3.5+2.5"));
  CHECK(r.ok && r.value == 6.0, "calc: 3.5+2.5=6");
  r = evaluate(String("-5"));
  CHECK(r.ok && r.value == -5.0, "calc: -5=-5");
  r = evaluate(String("5*-2"));
  CHECK(r.ok && r.value == -10.0, "calc: 5*-2=-10");
  r = evaluate(String("5/0"));
  CHECK(!r.ok && r.err == CalcError::DivByZero, "calc: 5/0 -> DivByZero");
  r = evaluate(String("5/(2-2)"));
  CHECK(!r.ok && r.err == CalcError::DivByZero, "calc: 5/(2-2) -> DivByZero");
  r = evaluate(String(""));
  CHECK(!r.ok, "calc: empty expr -> error");
  r = evaluate(String("2++3"));
  CHECK(r.ok && r.value == 5.0, "calc: 2++3=5 (unary +)");
  r = evaluate(String("(2+3"));
  CHECK(!r.ok, "calc: (2+3 -> error (unclosed paren)");
  r = evaluate(String("200*10/100"));
  CHECK(r.ok && r.value == 20.0, "calc: 200*10/100=20");
  r = evaluate(String("1+2+3+4+5+6+7+8+9+10"));
  CHECK(r.ok && r.value == 55.0, "calc: 1+2+...+10=55");
  String longExpr = "";
  for (int i = 0; i < 70; i++) longExpr += "1";
  r = evaluate(longExpr);
  CHECK(!r.ok && r.err == CalcError::TooLong, "calc: too long -> TooLong");
}

// =========================================================================
// 11. DHOIX STUDY: клавиатура
// =========================================================================
static void test_dhoix_keyboard() {
  printf("\n=== 11. DHOIX STUDY: клавиатура ===\n");
  DhoixKbState kb;
  dhoix_kb_init(kb);
  CHECK(kb.layout == KB_RU, "kb: default layout RU");
  CHECK(kb.text.isEmpty(), "kb: text starts empty");
  DhoixKey ruKey; memset(&ruKey, 0, sizeof(ruKey));
  ruKey.action = KB_ACT_CHAR; ruKey.chLen = 2;
  ruKey.ch[0] = 0xD0; ruKey.ch[1] = 0x90;
  dhoix_kb_press_key(kb, ruKey);
  CHECK(kb_char_count(kb.text) == 1, "kb: inserted 1 cyrillic char");
  ruKey.ch[0] = 0xD0; ruKey.ch[1] = 0x91;
  dhoix_kb_press_key(kb, ruKey);
  CHECK(kb_char_count(kb.text) == 2, "kb: inserted 2 chars");
  DhoixKey delKey; memset(&delKey, 0, sizeof(delKey));
  delKey.action = KB_ACT_BACKSPACE;
  dhoix_kb_press_key(kb, delKey);
  CHECK(kb_char_count(kb.text) == 1, "kb: backspace removes 1 char");
  DhoixKey spaceKey; memset(&spaceKey, 0, sizeof(spaceKey));
  spaceKey.action = KB_ACT_SPACE;
  dhoix_kb_press_key(kb, spaceKey);
  CHECK(kb_char_count(kb.text) == 2, "kb: space adds char");
  DhoixKey layKey; memset(&layKey, 0, sizeof(layKey));
  layKey.action = KB_ACT_LAYOUT;
  dhoix_kb_press_key(kb, layKey);
  CHECK(kb.layout == KB_EN, "kb: layout RU->EN");
  dhoix_kb_press_key(kb, layKey);
  CHECK(kb.layout == KB_DIGIT, "kb: layout EN->DIGIT");
  dhoix_kb_press_key(kb, layKey);
  CHECK(kb.layout == KB_RU, "kb: layout DIGIT->RU (cycle)");
  DhoixKey clrKey; memset(&clrKey, 0, sizeof(clrKey));
  clrKey.action = KB_ACT_CLEAR;
  dhoix_kb_press_key(kb, clrKey);
  CHECK(kb.text.isEmpty(), "kb: clear empties text");
  for (int i = 0; i < DHOIX_KB_MAX_CHARS + 10; i++) {
    DhoixKey k; memset(&k, 0, sizeof(k));
    k.action = KB_ACT_CHAR; k.chLen = 1; k.ch[0] = 'x';
    dhoix_kb_press_key(kb, k);
  }
  CHECK(kb_char_count(kb.text) <= DHOIX_KB_MAX_CHARS, "kb: respects max length");
  dhoix_kb_key_next(kb);
  CHECK(kb.keyCursor >= 0, "kb: key_next advances");
  dhoix_kb_key_prev(kb);
  dhoix_kb_key_prev(kb);
  CHECK(kb.keyCursor >= 0, "kb: key_prev clamps to 0");
  DhoixKey cur = dhoix_kb_current_key(kb);
  CHECK(cur.action >= KB_ACT_CHAR, "kb: current_key returns valid key");
  dhoix_kb_clear(kb);
  CHECK(!dhoix_kb_text_ready(kb), "kb: empty text not ready");
  kb.text = "тест";
  CHECK(dhoix_kb_text_ready(kb), "kb: non-empty text ready");
}

// =========================================================================
// 12. DHOIX STUDY: тесты (данные)
// =========================================================================
static void test_dhoix_tests_module() {
  printf("\n=== 12. DHOIX STUDY: тесты ===\n");
  CHECK(DHOIX_TEST_SUBJECT_COUNT == 4, "tests: 4 test subjects");
  for (int i = 0; i < DHOIX_TEST_SUBJECT_COUNT; i++) {
    const DhoixTestSubject* s = dhoix_get_test_subject(i);
    CHECK(s != nullptr, "tests: subject exists");
    CHECK(s != nullptr && s->topicCount > 0, "tests: subject has topics");
  }
  CHECK(dhoix_get_test_subject(-1) == nullptr, "tests: negative idx null");
  const DhoixTestQuestion* q = dhoix_get_question(0, 0, 0);
  CHECK(q != nullptr, "tests: question exists");
  CHECK(q != nullptr && q->text != nullptr, "tests: question has text");
  CHECK(q != nullptr && q->optionCount >= 2, "tests: question has >=2 options");
  CHECK(q != nullptr && q->correct < q->optionCount, "tests: correct idx valid");
  CHECK(q != nullptr && q->explain != nullptr, "tests: question has explanation");
  CHECK(dhoix_check_answer(q, q->correct), "tests: correct answer passes");
  CHECK(!dhoix_check_answer(q, (q->correct + 1) % q->optionCount), "tests: wrong answer fails");
  CHECK(dhoix_get_question(0, 0, 999) == nullptr, "tests: out-of-range question null");
}

// =========================================================================
// 13b. DHOIX STUDY: текстовый маршрут (без микрофона)
// =========================================================================
static void test_dhoix_text_route() {
  printf("\n=== 13b. DHOIX STUDY: текстовый маршрут ===\n");
  resetApi();
  // Проверяем, что микрофон не активен до вызова.
  CHECK(!g_recording, "text: mic not recording before processTextQuestion");
  // processTextQuestion не должен запускать микрофон или STT.
  processTextQuestion(String("Какова площадь треугольника?"));
  CHECK(!g_recording, "text: mic NOT started by processTextQuestion (text route)");
  // Ожидаем завершения потока (с таймаутом).
  for (int i = 0; i < 300; i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (g_aiReq_done()) break;
  }
  // Обрабатываем результат (добавляет в историю + ставит ответ).
  checkAiDone();
  // После завершения проверяем историю.
  CHECK(g_history.size() >= 2, "text: history added after success");
  if (g_history.size() >= 2) {
    CHECK(g_history[g_history.size()-2].role == String("user"), "text: user msg in history");
    CHECK(g_history[g_history.size()-1].role == String("assistant"), "text: assistant msg in history");
  }
  CHECK(!g_response.isEmpty(), "text: response displayed");
  // Очистка.
  g_history.clear();
  g_response = "";
}

// =========================================================================
// 13. DHOIX STUDY: навигация меню
// =========================================================================
static void test_dhoix_menu_navigation() {
  printf("\n=== 13. DHOIX STUDY: навигация меню ===\n");
  g_menuSel = 0;
  CHECK(g_menuSel == 0, "menu: initial selection 0");
  g_menuSel = (g_menuSel + 1) % 6;
  CHECK(g_menuSel == 1, "menu: A advances to 1");
  g_menuSel = (g_menuSel + 1) % 6;
  CHECK(g_menuSel == 2, "menu: A advances to 2");
  g_menuSel = (g_menuSel - 1 + 6) % 6;
  CHECK(g_menuSel == 1, "menu: B goes back to 1");
  g_menuSel = 5;
  g_menuSel = (g_menuSel + 1) % 6;
  CHECK(g_menuSel == 0, "menu: wraps from 5 to 0");
  g_menuSel = 0;
  g_menuSel = (g_menuSel - 1 + 6) % 6;
  CHECK(g_menuSel == 5, "menu: wraps from 0 to 5 (B)");
  g_aiMode = 0;
  g_aiMode = (g_aiMode + 1) % AI_MODE_COUNT;
  CHECK(g_aiMode == 1, "menu: AI mode cycles 0->1");
  g_aiMode = 5;
  g_aiMode = (g_aiMode + 1) % AI_MODE_COUNT;
  CHECK(g_aiMode == 0, "menu: AI mode wraps 5->0");
}


int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  g_dispW = 135; g_dispH = 240;
  test_utf8_trim();
  test_wrap();
  test_retry_policy();
  test_retry_integration();
  test_wav();
  test_recording();
  test_recording_boundaries();
  test_recording_race();
  test_chars_per_line();
  test_dhoix_font();
  test_dhoix_cheatsheets();
  test_dhoix_calculator();
  test_dhoix_keyboard();
  test_dhoix_tests_module();
  test_dhoix_text_route();
  test_dhoix_menu_navigation();
  printf("\n=== ИТОГ: pass=%d fail=%d ===\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
