/* ============================================================================
 *  M5StickC Plus2 — голосовой AI-ассистент (гибридная схема)
 *  СТО: распознавание речи — Whisper (OpenAI или Groq, флаг USE_GROQ_FOR_STT)
 *  Ответы: генерация — DeepSeek (модель deepseek-chat)
 * ==========================================================================
 *  Аппаратное обеспечение:
 *    - Плата M5StickC Plus2 (ESP32-PICO-V3-02, 8 МБ Flash, 2 МБ PSRAM)
 *    - Дисплей 1.14" TFT LCD (ST7789v2), 135 x 240
 *    - Микрофон SPM1423 (цифровой, I2S)
 *    - Кнопки: A (M5), B (боковая); C — питание, не используется
 *    - Пассивный буззер (запитывается через M5.Speaker)
 *    - Wi-Fi 2.4 ГГц
 *
 *  Библиотеки (Arduino IDE → Программы → Управление библиотеками):
 *    - M5Stack        — мета-библиотека (M5Unified 0.3.1, M5GFX,
 *                       M5StickCPlus2 1.0.2, глобальный объект StickCP2)
 *    - ArduinoJson    — 6.x или 7.x (сборка/разбор JSON для DeepSeek)
 *    - base64 не нужна.
 *
 *  Схема работы:
 *    1. Зажать кнопку A — запись с микрофона (I2S, 16 кГц, 16 бит, моно,
 *       Raw PCM → WAV в PSRAM). На экране — индикатор уровня и счётчик.
 *    2. Отпустить A — WAV отправляется в Whisper:
 *         - по умолчанию: OpenAI  /v1/audio/transcriptions  (whisper-1)
 *         - если USE_GROQ_FOR_STT: Groq /openai/v1/audio/transcriptions
 *           (whisper-large-v3-turbo) — fallback при недоступности OpenAI
 *       → получаем текст.
 *    3. Текст отправляется в DeepSeek /chat/completions (deepseek-chat)
 *       → получаем ответ.
 *    4. Ответ выводится на экран с переносом строк; прокрутка — кнопка B.
 *    5. Буззер сигналит: старт записи / успех / ошибка.
 *    6. Через IDLE_SLEEP_MS бездействия — «сон»: экран и Wi-Fi выключаются,
 *       пробуждение — любое нажатие кнопки.
 *
 *  Примечание по HTTPClient (верифицировано по исходникам arduino-esp32):
 *    - В современных сердцах (2.0.13+, 2.0.17, 3.x/4.x) HTTPClient имеет
 *      API: begin(client, url) + POST(payload, size) / POST(String).
 *      setBody()/setClient()/getResponseCode() существовали только в
 *      legacy-коре 1.0.x и удалены — бинарные данные передаём через
 *      POST(uint8_t*, size_t). POST() возвращает HTTP-код напрямую
 *      (>0 — статус, <0 — ошибка сети), поэтому getResponseCode() не нужен.
 *    - Совместимость 2.x и 3.x: в этом API они не различаются.
 *
 *  Принцип записи (M5Unified 0.3.x): микрофон обслуживает собственная
 *  capture-задача. record() НЕ блокирует — он ставит в очередь запрос на
 *  запись одного блока (максимум 2 слота: isRecording() < 2); когда блок
 *  заполняется, слот освобождается. При отпускании кнопки ждём
 *  isRecording() == 0 — все поставленные блоки гарантированно записаны.
 * ========================================================================== */

#include <M5StickCPlus2.h>    // периферия: M5Unified 0.3.1 + M5GFX (StickCP2)
#include <WiFi.h>             // Wi-Fi
#include <HTTPClient.h>       // HTTP/HTTPS-запросы
#include <WiFiClientSecure.h> // TLS-клиент
#include <ArduinoJson.h>      // JSON (DeepSeek)
#include <vector>
#include <string>
#include <cmath>
#include <cstring>
#include <new>
#include <esp_heap_caps.h>    // heap_caps_malloc (PSRAM)

/* ============================================================================
 *  КОНФИГУРАЦИЯ — два разных сервиса, все ключи здесь
 * ========================================================================== */

// --- Сеть Wi-Fi ---
const char* WIFI_SSID     = "YOUR_SSID";        // имя сети
const char* WIFI_PASSWORD = "YOUR_PASSWORD";    // пароль сети

// --- Сервис 1: OpenAI (Whisper — распознавание речи) ---
const char* OPENAI_API_KEY  = "sk-YOUR-OPENAI-KEY";
const char* OPENAI_BASE_URL = "https://api.openai.com/v1";
const char* WHISPER_MODEL   = "whisper-1";       // модель STT OpenAI

// --- Сервис 2: DeepSeek (генерация ответов) ---
const char* DEEPSEEK_API_KEY  = "sk-YOUR-DEEPSEEK-KEY";
const char* DEEPSEEK_BASE_URL = "https://api.deepseek.com";
const char* DEEPSEEK_MODEL    = "deepseek-chat"; // модель чата DeepSeek

// --- Fallback: Groq для распознавания речи (если OpenAI недоступен) ---
// При USE_GROQ_FOR_STT == true Whisper идёт через Groq.
constexpr bool USE_GROQ_FOR_STT = false;
const char* GROQ_API_KEY     = "sk-YOUR-GROQ-KEY";
const char* GROQ_BASE_URL    = "https://api.groq.com/openai/v1";
const char* GROQ_WHISPER_MODEL = "whisper-large-v3-turbo";

// Системный промпт для DeepSeek: короткие ответы (экран 135x240 мало).
// ВНИМАНИЕ: встроенный шрифт M5GFX — только латынь. Ответы на английском
// отобразятся корректно; для русского нужен кастомный кириллический шрифт.
const char* SYSTEM_PROMPT =
    "You are a concise voice assistant. Answer the user's question briefly, "
    "in plain language, at most 2-3 short sentences.";

/* ============================================================================
 *  ПАРАMETРЫ ЗАПИСИ / СЕТИ / ЭНЕРГОСБЕРЕЖЕНИЯ
 * ========================================================================== */

constexpr uint32_t SAMPLE_RATE       = 16000;   // Гц — оптимально для Whisper
constexpr size_t   REC_BLOCK_BYTES   = 1024;    // блок записи (512 образцов)
constexpr uint32_t MAX_RECORD_SECONDS = 10;     // макс. запись (10 с = 320 КБ PCM)
constexpr uint32_t HTTP_TIMEOUT_MS    = 60000;  // таймаут HTTP-запроса
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000; // таймаут подключения Wi-Fi
constexpr uint32_t WIFI_RETRY_MS      = 30000;  // пауза между попытками авто-подключения
constexpr uint32_t IDLE_SLEEP_MS      = 60000;  // «сон» через 60 с бездействия
constexpr uint32_t MIC_MIN_BYTES      = SAMPLE_RATE / 4; // 0.25 с — мин. запись

// Разметка экрана (135 x 240, поворот 1)
constexpr int HEADER_Y   = 0;
constexpr int STATUS_Y   = 10;
constexpr int RESPONSE_Y = 24;
constexpr int LINE_HEIGHT = 13;
constexpr size_t CHARS_PER_LINE = 22; // 135 / 6 ≈ 22 (шрифт 6x8)

// Разделитель multipart/form-data
static const char BOUNDARY[] = "----M5StickCPlus2DeepSeekBoundary";

/* ============================================================================
 *  СОСТОЯНИЯ И ГЛАВНЫЕ ПЕРЕМЕННЫЕ
 * ========================================================================== */

enum AppState { ST_IDLE, ST_RECORDING, ST_SENDING, ST_SLEEP };
static AppState g_state = ST_IDLE;

static String   g_status;        // статус на экране («Ready», «Transcribing...»)
static String   g_response;      // ответ ассистента / сообщение об ошибке
static String   g_lastError;     // последняя ошибка (для Seriала)
static std::vector<String> g_lines; // ответ, разбитый на ряды
static size_t   g_scroll = 0;    // сдвиг при прокрутке (в рядах)
static uint32_t g_lastActivity = 0; // мгновение последнего действия

/* ============================================================================
 *  АЛЛОКАТОР ДИНАМИЧЕСКИХ БУФЕРОВ, ПРЕДПОЧИТАЮЩИЙ PSRAM
 *  (WAV, multipart-тело и буфер записи — всё в PSRAM, чтобы не было OOM
 *   во внутреннем HEAP ESP32-PICO-V3-02)
 * ========================================================================== */
struct PsramAllocator {
  using value_type = uint8_t;
  PsramAllocator() = default;
  PsramAllocator(const PsramAllocator&) = default;
  // Ребиндинг для std::vector (альлокатор не является шаблоном)
  template <class U> struct rebind { using other = PsramAllocator; };
  uint8_t* allocate(size_t n) {
    uint8_t* p = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_8BIT); // PSRAM/внутренняя
    if (!p) p = (uint8_t*)malloc(n);                            // откладка
    if (!p) throw std::bad_alloc();
    return p;
  }
  void deallocate(uint8_t* p, size_t) { free(p); }
};
using PsramVector = std::vector<uint8_t, PsramAllocator>;

/* ============================================================================
 *  ПРОТОТИПЫ ФУНКЦИЙ
 * ========================================================================== */
bool   connectWiFi();
bool   recordAudio(PsramVector& out);
bool   transcribeAudio(const PsramVector& pcm, String& text);
bool   chatWithDeepSeek(const String& question, String& answer);
bool   processUtterance(const PsramVector& pcm); // orchestrator: STT → DSK
void   displayResponse();
void   setResponse(const String& text);
void   setStatus(const String& text);
void   drawScreen();
void   drawRecordingUI(uint32_t elapsedMs, int rms);
void   drawHeader();
void   scrollResponse(int lines);
void   beep(int times);
int    computeRms(const uint8_t* data, size_t len);
bool   isValidWavHeader(const PsramVector& wav);
std::vector<String> wrapText(const String& text, size_t maxChars);
void   buildWav(const PsramVector& pcm, PsramVector& wav);
PsramVector buildMultipartBody(const PsramVector& wav, const char* model);
String apiErrorString(const char* service, int httpCode, const String& body);
void   enterSleep();
void   wakeUp();
void   sleepLoop();

/* ============================================================================
 *  ПОДКЛЮЧЕНИЕ К Wi-Fi (с таймаутом)
 * ========================================================================== */
bool connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false);
  delay(100);

  Serial.printf("[WiFi] Подключение к сети «%s»...\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  uint32_t start = millis();
  while (millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
    if (WiFi.isConnected()) {
      Serial.printf("[WiFi] Подключено. IP: %s\n",
                    WiFi.localIP().toString().c_str());
      return true;
    }
    delay(200);
  }
  Serial.println("[WiFi] Ошибка: не удалось подключиться");
  return false;
}

/* ============================================================================
 *  ЗАПИСЬ АУДИО С МИКРОФОНА (I2S, SPM1423)
 *  out — буфер Raw PCM (16 бит, моно, little-endian), PSRAM.
 *  Возвращает true при успешной записи.
 * ========================================================================== */
bool recordAudio(PsramVector& out) {
  // Микросфон и спикер/буззер на этой плате используют один аудиопорт
  // (официальный пример mic.ino): их нельзя использовать одновременно.
  if (!StickCP2.Mic.isEnabled()) {
    setResponse("Микрофон недоступен");
    return false;
  }

  // 1) Короткий звук — сигнал о старте записи.
  beep(1);

  StickCP2.Speaker.end();
  if (!StickCP2.Mic.begin()) {
    StickCP2.Speaker.begin(); // возвращаем спикер
    setResponse("Не удалось запустить микрофон");
    return false;
  }

  // 2) Буфер записи на PSRAM (один динамический буфер, без копий).
  const size_t maxBytes = (size_t)SAMPLE_RATE * sizeof(int16_t) * MAX_RECORD_SECONDS;
  try {
    if (out.capacity() < maxBytes) out.resize(maxBytes);
  } catch (const std::bad_alloc&) {
    StickCP2.Mic.end();
    StickCP2.Speaker.begin();
    setResponse("Не хватает памяти для записи");
    return false;
  }

  // 3) Круговой цикл: пока кнопка A нажата (с пределом времени),
  //    поставляем блоки в очередь capture-задачи.
  size_t filled = 0;         // уже поставлено в очередь байт
  size_t blockStart = 0;     // начало последнего поставленного блока
  uint32_t start = millis();

  while (StickCP2.BtnA.isPressed() &&
         (millis() - start) < MAX_RECORD_SECONDS * 1000UL) {
    // Слот свободен, пока capture-задача не занята двумя буферами.
    while (filled < maxBytes && StickCP2.Mic.isRecording() < 2) {
      size_t chunk = maxBytes - filled;
      if (chunk > REC_BLOCK_BYTES) chunk = REC_BLOCK_BYTES;
      if (!StickCP2.Mic.record(out.data() + filled, chunk, SAMPLE_RATE, false))
        break; // слот занят — попробуем позже
      filled += chunk;
      blockStart = filled - chunk;
    }
    // Индикатор уровня сигнала и анимация
    drawRecordingUI(millis() - start,
                    computeRms(out.data() + blockStart, filled - blockStart));
    StickCP2.update();
    delay(8);
  }

  // 4) Дождёмся, пока capture-задача не заполнит все поставленные блоки.
  while (StickCP2.Mic.isRecording() > 0) {
    StickCP2.update();
    delay(2);
  }

  StickCP2.Mic.end();
  StickCP2.Speaker.begin(); // возвращаем спикер/буззер

  out.resize(filled);

  if (filled < MIC_MIN_BYTES) {
    setResponse("Запись пуста — зажмите кнопку A дольше");
    return false;
  }
  return true;
}

/* ============================================================================
 *  РАСПОЗНАВАНИЕ РЕЧИ — transcribeAudio()
 *  WAV → multipart/form-data POST в Whisper (OpenAI или Groq по флагу).
 *  Возвращает true и заполняет text при успехе.
 * ========================================================================== */
bool transcribeAudio(const PsramVector& pcm, String& text) {
  // 1) Собираем WAV (44-байтный заголовок + PCM) и проверяем заголовок.
  PsramVector wav;
  buildWav(pcm, wav);
  if (!isValidWavHeader(wav)) {
    g_lastError = "Ошибка: некорректный заголовок WAV";
    return false;
  }

  // 2) Выбираем сервис STT по флагу (два разных сервиса).
  const char* apiKey;
  const char* baseUrl;
  const char* model;
  const char* service;
#if USE_GROQ_FOR_STT
  apiKey   = GROQ_API_KEY;
  baseUrl  = GROQ_BASE_URL;
  model    = GROQ_WHISPER_MODEL;
  service  = "Groq";
#else
  apiKey   = OPENAI_API_KEY;
  baseUrl  = OPENAI_BASE_URL;
  model    = WHISPER_MODEL;
  service  = "OpenAI";
#endif

  String url = String(baseUrl) + "/audio/transcriptions";

  WiFiClientSecure wcs;
  wcs.setInsecure(); // для прототипа пропускаем проверку сертификата.
                     // В проде используйте wcs.setCACert(rootCA).

  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос (STT)";
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(apiKey));

  // Biнарное multipart-тело в PSRAM.
  // NOTE: setBody() удалён в современных HTTPClient (2.0.13+/3.x) —
  // бинарные данные передаём через POST(payload, size).
  PsramVector body = buildMultipartBody(wav, model);
  int code = http.POST(body.data(), body.size()); // >0 — HTTP-код, <0 — ошибка

  String resp = http.getString();
  http.end();

  if (code < 0) {
    g_lastError = String(service) + " STT: ошибка сети: " +
                  http.errorToString(code);
    return false;
  }
  if (code != 200) {
    g_lastError = apiErrorString(service, code, resp);
    return false;
  }

  // 3) Парсинг JSON: {"text": "..."}
  DynamicJsonDocument doc(2048);
  if (deserializeJson(doc, resp)) {
    g_lastError = String(service) + " STT: некорректный JSON-ответ";
    return false;
  }
  const char* t = doc["text"];
  if (!t || !*t) {
    g_lastError = String(service) + " STT: пустой ответ";
    return false;
  }
  text = t;
  return true;
}

/* ============================================================================
 *  ГЕНЕРАЦИЯ ОТВЕТА — chatWithDeepSeek()
 *  text → JSON POST в DeepSeek /chat/completions (модель deepseek-chat).
 * ========================================================================== */
bool chatWithDeepSeek(const String& question, String& answer) {
  String url = String(DEEPSEEK_BASE_URL) + "/chat/completions";

  WiFiClientSecure wcs;
  wcs.setInsecure(); // TODO(prod): wcs.setCACert(rootCA) вместо setInsecure

  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос (DeepSeek)";
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(DEEPSEEK_API_KEY));
  http.addHeader("Content-Type", "application/json");

  // Сборка тела запроса через ArduinoJson.
  DynamicJsonDocument doc(4096);
  doc["model"] = DEEPSEEK_MODEL;
  JsonObject msgs = doc.createNestedObject("messages");
  {
    JsonObject m = msgs.add().to<JsonObject>();
    m["role"] = "system";
    m["content"] = SYSTEM_PROMPT;
  }
  {
    JsonObject m = msgs.add().to<JsonObject>();
    m["role"] = "user";
    m["content"] = question.c_str();
  }

  char buf[4096];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  if (n == 0) {
    http.end();
    g_lastError = "DeepSeek: текст запроса слишком длинный";
    return false;
  }

  int code = http.POST(String(buf));
  String resp = http.getString();
  http.end();

  if (code < 0) {
    g_lastError = "DeepSeek: ошибка сети: " + http.errorToString(code);
    return false;
  }
  if (code != 200) {
    g_lastError = apiErrorString("DeepSeek", code, resp);
    return false;
  }

  // Парсинг ответа: {"choices":[{"message":{"content":"..."}}]}
  DynamicJsonDocument rdoc(8192);
  if (deserializeJson(rdoc, resp)) {
    g_lastError = "DeepSeek: некорректный JSON-ответ";
    return false;
  }
  const char* c = rdoc["choices"][0]["message"]["content"];
  if (!c || !*c) {
    g_lastError = "DeepSeek: пустой ответ";
    return false;
  }
  answer = c;
  return true;
}

/* ============================================================================
 *  ОБЩАЯ ОБРАБОТКА ВСЕЙ ФРАЗЫ: STT → DeepSeek
 * ========================================================================== */
bool processUtterance(const PsramVector& pcm) {
  // Если сеть упала — один раз попытаемся переподключиться.
  if (!WiFi.isConnected()) {
    if (!connectWiFi()) {
      setResponse("Нет сети Wi-Fi");
      return false;
    }
  }

  // 1) Распознавание речи (Whisper OpenAI или Groq)
  setStatus("Transcribing...");
  String transcript;
  if (!transcribeAudio(pcm, transcript)) {
    setResponse(g_lastError);
    return false;
  }
  Serial.printf("[STT]  Распознано: %s\n", transcript.c_str());

  // 2) Генерация ответа (DeepSeek)
  setStatus("Thinking...");
  String answer;
  if (!chatWithDeepSeek(transcript, answer)) {
    setResponse(g_lastError);
    return false;
  }

  setStatus("Ready");
  setResponse(answer);
  return true;
}

/* ============================================================================
 *  ОБЩАЯ СМОТРА ОШИБОК API (401/403/429/5xx)
 * ========================================================================== */
String apiErrorString(const char* service, int httpCode, const String& body) {
  if (httpCode == 401) return String(service) + ": ошибка 401 — неверный API_KEY";
  if (httpCode == 403) return String(service) + ": ошибка 403 — доступ запрещён";
  if (httpCode == 429) return String(service) + ": ошибка 429 — превышен лимит";
  if (httpCode >= 500)  return String(service) + ": ошибка " + String(httpCode) + " — проблема на сервере";
  return String(service) + ": ошибка " + String(httpCode) + ": " +
         body.substring(0, 100);
}

/* ============================================================================
 *  ВЫВОД ОТВЕТА НА ЭКРАН (перенос строк + прокрутка)
 * ========================================================================== */

// Сохраняет текст, разбивает на ряды и перерисовывает экран.
void setResponse(const String& text) {
  g_response = text;
  g_lines = wrapText(text, CHARS_PER_LINE);
  g_scroll = 0;
  displayResponse();
}

// Рисует текущий ответ / статус на экране.
void displayResponse() {
  drawScreen();
}

// Заголовок.
void drawHeader() {
  StickCP2.Display.setTextSize(1);
  StickCP2.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  StickCP2.Display.setCursor(0, HEADER_Y);
  StickCP2.Display.print("AI Assistant");
}

// Статус + перерисовка.
void setStatus(const String& text) {
  g_status = text;
  drawScreen();
}

// Полная отрисовка: заголовок, статус, ряды ответа (с прокруткой).
void drawScreen() {
  StickCP2.Display.startWrite();
  StickCP2.Display.fillScreen(TFT_BLACK);

  drawHeader();

  if (!g_status.isEmpty()) {
    StickCP2.Display.setTextSize(1);
    StickCP2.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
    StickCP2.Display.setCursor(0, STATUS_Y);
    StickCP2.Display.print(g_status.c_str());
  }

  StickCP2.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  const size_t linesPerScreen = (240 - RESPONSE_Y) / LINE_HEIGHT;
  size_t i = g_scroll;
  int y = RESPONSE_Y;
  while (i < g_lines.size() && i < g_scroll + linesPerScreen) {
    StickCP2.Display.setCursor(0, y);
    StickCP2.Display.print(g_lines[i].c_str());
    i++;
    y += LINE_HEIGHT;
  }
  StickCP2.Display.display();
}

// Прокрутка ответа на `lines` рядов вверх (кнопка B), без выхода за пределы.
void scrollResponse(int lines) {
  size_t maxScroll = 0;
  if (g_lines.size() > 0) {
    size_t linesPerScreen = (240 - RESPONSE_Y) / LINE_HEIGHT;
    if (g_lines.size() > linesPerScreen)
      maxScroll = g_lines.size() - linesPerScreen;
  }
  int next = (int)g_scroll + lines;
  if (next < 0) next = 0;
  if ((size_t)next > maxScroll) next = (int)maxScroll;
  g_scroll = (size_t)next;
  drawScreen();
}

// Экран записи: счётчик времени, индикатор уровня, анимация.
void drawRecordingUI(uint32_t elapsedMs, int rms) {
  StickCP2.Display.startWrite();
  StickCP2.Display.fillScreen(TFT_BLACK);

  drawHeader();

  StickCP2.Display.setTextSize(1);
  StickCP2.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  StickCP2.Display.setCursor(0, STATUS_Y);
  StickCP2.Display.print("Recording ");
  StickCP2.Display.printf("%02d:%02d", (int)(elapsedMs / 60000),
                          (int)((elapsedMs / 1000) % 60));

  // Индикатор уровня сигнала
  int barW = (rms >= 3000) ? 110 : ((rms * 110) / 3000);
  StickCP2.Display.drawRect(0, 40, 110, 10, TFT_WHITE);
  if (barW > 0)
    StickCP2.Display.fillRect(2, 42, barW, 6, TFT_GREEN);

  // Бегущая крупица — простая анимация
  if ((millis() / 400) % 2 == 0)
    StickCP2.Display.fillCircle(120, 20, 4, TFT_YELLOW);

  StickCP2.Display.display();
}

// Разбивает текст на ряды по maxChars символов (перенос по словам).
std::vector<String> wrapText(const String& text, size_t maxChars) {
  std::vector<String> lines;
  String cur;
  for (size_t i = 0; i < text.length(); i++) {
    cur += text[i];
    if (cur.length() >= maxChars) {
      size_t space = cur.lastIndexOf(' ');
      if (space > 0 && space + 1 < cur.length()) {
        lines.push_back(cur.substring(0, space));
        cur = cur.substring(space + 1);
      } else {
        lines.push_back(cur);
        cur = "";
      }
    }
  }
  if (!cur.isEmpty()) lines.push_back(cur);
  return lines;
}

/* ============================================================================
 *  ЗВУКОВЫЕ СИГНАЛЫ (буззер через M5.Speaker)
 *  times — сколько коротких гудков.
 * ========================================================================== */
void beep(int times) {
  for (int i = 0; i < times; i++) {
    StickCP2.Speaker.tone(1000, 60); // 1 кГц, 60 мс
    delay(120);
  }
}

/* ============================================================================
 *  ВСПОМОГАТЕЛЬНЫЕ ФУНКЦИИ АУДИО
 * ========================================================================== */

// RMS последнего блока — для индикатора уровня сигнала.
int computeRms(const uint8_t* data, size_t len) {
  size_t samples = len / 2;
  if (samples == 0) return 0;
  uint32_t sum = 0;
  for (size_t i = 0; i < samples; i++) {
    int16_t s = (int16_t)((data[2 * i] | ((uint16_t)data[2 * i + 1] << 8)));
    sum += (uint32_t)s * (uint32_t)s;
  }
  return (int)sqrt(sum / samples);
}

// Проверка корректности заголовка WAV: RIFF / WAVE / fmt  / data.
bool isValidWavHeader(const PsramVector& wav) {
  if (wav.size() < 44) return false;
  const uint8_t* w = wav.data();
  return memcmp(w + 0, "RIFF", 4) == 0 &&
         memcmp(w + 8, "WAVE", 4) == 0 &&
         memcmp(w + 12, "fmt ", 4) == 0 &&
         memcmp(w + 36, "data", 4) == 0;
}

// Добавляет 44-байтный заголовок WAV (PCM 16 бит, моно, SAMPLE_RATE).
static void putLE16(uint8_t* p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static void putLE32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = v >> 24;
}

void buildWav(const PsramVector& pcm, PsramVector& wav) {
  const uint32_t dataLen = (uint32_t)pcm.size();
  const uint32_t riffLen = 36 + dataLen;
  wav.resize(44 + dataLen);
  uint8_t* w = wav.data();
  memcpy(w + 0, "RIFF", 4);
  putLE32(w + 4, riffLen);
  memcpy(w + 8, "WAVE", 4);
  memcpy(w + 12, "fmt ", 4);
  putLE32(w + 16, 16);            // размер структуры fmt
  putLE16(w + 20, 1);             // PCM
  putLE16(w + 22, 1);             // 1 канал (моно)
  putLE32(w + 24, SAMPLE_RATE);   // частота
  putLE32(w + 28, SAMPLE_RATE * 2); // битрейт (16 бит * 1 канал)
  putLE16(w + 32, 2);             // блок align
  putLE16(w + 34, 16);            // бит на образец
  memcpy(w + 36, "data", 4);
  putLE32(w + 40, dataLen);
  memcpy(w + 44, pcm.data(), dataLen);
}

// Собирает multipart/form-data тело (бинарное WAV + модель) в PSRAM.
PsramVector buildMultipartBody(const PsramVector& wav, const char* model) {
  PsramVector body;
  body.reserve(wav.size() + 512);

  auto append = [&](const char* s) {
    body.insert(body.end(), s, s + strlen(s));
  };

  append("--");
  body.insert(body.end(), BOUNDARY, BOUNDARY + strlen(BOUNDARY));
  append("\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n");
  append("Content-Type: audio/wav\r\n\r\n");
  body.insert(body.end(), wav.begin(), wav.end()); // бинарное аудио

  append("\r\n--");
  body.insert(body.end(), BOUNDARY, BOUNDARY + strlen(BOUNDARY));
  append("\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n");
  body.insert(body.end(), model, model + strlen(model));

  append("\r\n--");
  body.insert(body.end(), BOUNDARY, BOUNDARY + strlen(BOUNDARY));
  append("--\r\n");
  return body;
}

/* ============================================================================
 *  ЭНЕРГОСБЕРЕЖЕНИЕ: «сон» и пробуждение
 * ========================================================================== */
void enterSleep() {
  Serial.println("[sleep] Экран и Wi-Fi отключены (сон)");
  StickCP2.Display.setBrightness(0); // выключаем панель
  WiFi.disconnect(true);             // снимаем с сети
  g_state = ST_SLEEP;
}

void wakeUp() {
  Serial.println("[wake] Пробуждение по кнопке");
  StickCP2.Display.setBrightness(255);
  if (!WiFi.isConnected()) connectWiFi();
  setStatus("Ready");
  g_state = ST_IDLE;
  g_lastActivity = millis();
}

// В сне слушаем кнопки: любое нажатие — пробуждение.
void sleepLoop() {
  StickCP2.update();
  if (StickCP2.BtnA.wasPressed() || StickCP2.BtnB.wasPressed() ||
      StickCP2.BtnA.isPressed() || StickCP2.BtnB.isPressed()) {
    wakeUp();
  }
}

/* ============================================================================
 *  SETUP
 * ========================================================================== */
void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println("[init] M5StickC Plus2 — гибридный AI-ассистент "
                 "(Whisper + DeepSeek)");

  auto cfg = M5.config();          // стандартная конфигурация M5Unified
  StickCP2.begin(cfg);             // дисплей, кнопки, спикер

  StickCP2.Display.setRotation(1); // 135 x 240
  StickCP2.Display.setBrightness(255);
  M5.Lcd.setTextWrap(true);        // перенос строк
  StickCP2.Display.setTextSize(1);
  StickCP2.Speaker.setVolume(255); // громкость буззера

  // Настройка микрофона: 16 кГц — оптимально для Whisper
  auto mcfg = StickCP2.Mic.config();
  mcfg.sample_rate = SAMPLE_RATE;
  StickCP2.Mic.config(mcfg);

  g_lastActivity = millis();
  setStatus("WiFi...");

  if (connectWiFi()) {
    setStatus("Ready");
  } else {
    setStatus("No WiFi");
    setResponse("Не удалось подключиться к Wi-Fi\nПроверьте SSID и пароль");
  }
}

/* ============================================================================
 *  LOOP — простая машина состояний
 * ========================================================================== */
void loop() {
  StickCP2.update(); // обновление кнопок и динамики спикера

  switch (g_state) {
  case ST_SLEEP:
    sleepLoop();
    break;

  case ST_IDLE: {
    // Авто-переподключение при потере сети (с охлаждением, чтобы не
    // пинговать каждую секунду).
    static uint32_t lastWifiTry = 0;
    if (!WiFi.isConnected() && millis() - lastWifiTry > WIFI_RETRY_MS) {
      lastWifiTry = millis();
      if (connectWiFi()) setStatus("Ready");
    }

    // Удержание кнопки A — запись и обработка фразы.
    if (StickCP2.BtnA.isPressed()) {
      g_lastActivity = millis();
      g_state = ST_RECORDING;

      PsramVector audio; // буфер записи на PSRAM
      if (recordAudio(audio)) {
        g_state = ST_SENDING;
        if (processUtterance(audio)) {
          beep(2); // успешная отправка — два коротких гудка
        } else {
          beep(3); // ошибка — три гудка
        }
      } else {
        beep(3); // ошибка записи
      }
      g_state = ST_IDLE;
      g_lastActivity = millis();
    }

    // Кнопка B — прокрутка ответа вверх.
    if (!g_lines.empty() && StickCP2.BtnB.wasPressed()) {
      scrollResponse(2);
      g_lastActivity = millis();
    }

    // Энергосбережение: сон после длительного бездействия.
    if (millis() - g_lastActivity > IDLE_SLEEP_MS) {
      enterSleep();
    }
    break;
  }

  default:
    // ST_RECORDING / ST_SENDING управляются блокирующими вызовами.
    break;
  }
}
