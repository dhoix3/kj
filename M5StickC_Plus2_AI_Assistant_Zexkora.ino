/* ============================================================================
 *  M5StickC Plus2 — голосовой AI-ассистент (два провайдера)
 *  STT:  WAV -> Groq    /audio/transcriptions (WHISPER_MODEL) -> текст
 *  Чат:  текст -> Zexkora /chat/completions (CHAT_MODEL)     -> ответ
 *  ESP32-PICO-V3-02 (2 МБ PSRAM), ST7789v2 135x240, микрофон SPM1423 (I2S),
 *  кнопки A/B, буззер. M5Unified 0.3.1 (объект M5), ArduinoJson 6.x/7.x,
 *  Arduino-ESP32 core 2.0.17+/3.x.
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
#include <esp_heap_caps.h> // heap_caps_malloc (PSRAM)

// ========================= КОНФИГУРАЦИЯ (ключи вписывает пользователь) =========================
// --- Wi-Fi ---
const char* WIFI_SSID     = "YOUR_SSID";
const char* WIFI_PASSWORD = "YOUR_PASSWORD";

// --- Чат: Zexkora AI Gateway ---
const char* ZEXKORA_API_KEY  = "sk-YOUR-ZEXKORA-KEY";
const char* ZEXKORA_BASE_URL = "https://api.zexkora.cc/v1";
const char* CHAT_MODEL       = "deepseek-v4.1-flash";

// --- STT: Groq (бесплатный Whisper, OpenAI-совместимый) ---
const char* GROQ_API_KEY     = "gsk_YOUR-GROQ-KEY";
const char* GROQ_BASE_URL    = "https://api.groq.com/openai/v1";
const char* WHISPER_MODEL    = "whisper-large-v3-turbo";

// --- TLS: корневой сертификат (пусть пользователь подставит свой; пустой = временно insecure) ---
// Для production заполните rootCA PEM-строкой (например, DigiCert/Let's Encrypt).
const char* TLS_CA_CERT     = "";

const char* SYSTEM_PROMPT =
    "You are a concise voice assistant. Answer briefly, 2-3 short sentences.";

// Параметры записи / сети / энергосбережения
constexpr uint32_t SAMPLE_RATE = 16000;                  // Гц — оптимально для Whisper
constexpr size_t   REC_BLOCK_BYTES = 1024;               // блок записи (512 образцов, 16 бит)
constexpr uint32_t MAX_RECORD_SECONDS = 10;              // макс. запись (10 с = 320 КБ PCM)
constexpr uint32_t REC_FINISH_TIMEOUT_MS = 5000;         // таймаут ожидания завершения записи
constexpr uint32_t HTTP_TIMEOUT_MS = 60000;              // таймаут HTTP-запроса
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000;      // таймаут подключения Wi-Fi
constexpr uint32_t WIFI_RETRY_MS = 30000;                // пауза между авто-подключениями
constexpr uint32_t IDLE_SLEEP_MS = 60000;                // «сон» через 60 с бездействия
constexpr uint32_t BTN_LONGPRESS_MS = 800;               // удержание кнопки B для очистки
constexpr uint32_t MIC_MIN_BYTES = SAMPLE_RATE / 4;      // мин. запись (0.25 с)

// Разметка экрана (используются реальные размеры дисплея)
constexpr int HEADER_H = 14, STATUS_Y = 16, BAR_Y = 22, BAR_H = 6;
constexpr int LINE_HEIGHT = 13, MARGIN_X = 0;
constexpr size_t CHARS_PER_LINE = 22;   // 135 / 6 ≈ 22 (шрифт 6x8)
constexpr uint8_t HIST_MAX = 10;        // макс. сообщений в истории диалога
static const char BOUNDARY[] = "----M5StickCPlus2Boundary";

// Состояния и глобальные переменные
enum AppState { ST_IDLE, ST_RECORDING, ST_SENDING, ST_SLEEP };
static AppState g_state = ST_IDLE;
static String   g_status, g_response, g_lastError;
static std::vector<String> g_lines;   // ответ, разбитый на ряды
static size_t   g_scroll = 0;         // сдвиг при прокрутке (в рядах)
static uint32_t g_lastActivity = 0;   // мгновение последнего действия
static bool     g_recording = false;  // флаг активной записи (защита от повтора)

// История диалога: каждое сообщение = {role, content}. Не хранит ключи/пароли.
struct Msg { String role; String content; };
static std::vector<Msg> g_history;

// Аллокатор, предпочитающий PSRAM: WAV и multipart-тело не должны
// плодиться во внутреннем HEAP ESP32 — иначе OOM.
// MALLOC_CAP_SPIRAM гарантирует именно PSRAM; если она недоступна — fallback 8BIT.
struct PsramAllocator {
  using value_type = uint8_t;
  PsramAllocator() = default;
  PsramAllocator(const PsramAllocator&) = default;
  template <class U> struct rebind { using other = PsramAllocator; };
  static bool psramOk() { return heap_caps_check_capability(MALLOC_CAP_SPIRAM); }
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

// Подключение к Wi-Fi (с таймаутом)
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

// --- UI: заголовок, индикаторы, экран ---
void drawHeader() {
  M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(0, 2); M5.Display.print("AI Assistant");
  // Индикатор Wi-Fi справа
  int32_t w = M5.Display.width();
  if (WiFi.isConnected()) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.setCursor(w - 12, 2); M5.Display.print("WiFi");
  } else {
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.setCursor(w - 10, 2); M5.Display.print("!");
  }
}

void drawBattery() {
  // Индикатор заряда в правом верхнем углу (ниже header)
  int32_t w = M5.Display.width();
  int32_t lvl = M5.Power.getBatteryLevel(); // -1 = нет батареи / неподдерж.
  M5.Display.setTextSize(1);
  if (lvl < 0) {
    M5.Display.setTextColor(TFT_GRAY, TFT_BLACK);
    M5.Display.setCursor(w - 16, 14); M5.Display.print("USB");
  } else {
    M5.Display.setTextColor(lvl < 20 ? TFT_RED : (lvl < 50 ? TFT_YELLOW : TFT_GREEN), TFT_BLACK);
    M5.Display.setCursor(w - 16, 14); M5.Display.printf("%3d%%", (int)lvl);
  }
}

void drawScreen() {
  M5.Display.fillScreen(TFT_BLACK);
  drawHeader(); drawBattery();
  if (!g_status.isEmpty()) { // строка статуса
    M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
    M5.Display.setCursor(0, STATUS_Y); M5.Display.print(g_status.c_str());
  }
  // Ряды ответа с прокруткой, с учётом реального высоты дисплея
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  int32_t bottom = M5.Display.height() - 2;
  int32_t linesPerScreen = (bottom - top) / LINE_HEIGHT;
  if (linesPerScreen <= 0) linesPerScreen = 1;
  for (size_t i = g_scroll, n = 0; i < g_lines.size() && n < (size_t)linesPerScreen; i++, n++) {
    M5.Display.setCursor(MARGIN_X, top + n * LINE_HEIGHT);
    M5.Display.print(g_lines[i].c_str());
  }
  M5.Display.display();
}

void setStatus(const String& text) { g_status = text; drawScreen(); }

// UTF-8-aware разбиение: работает по кодовым точкам, не по байтам (кириллица)
std::vector<String> wrapText(const String& text, size_t maxChars) {
  std::vector<String> lines;
  String cur; size_t count = 0;
  for (size_t i = 0; i < text.length(); ) {
    // decode кодовую точку UTF-8 (1-4 байта)
    uint8_t c = (uint8_t)text[i];
    size_t len = 1;
    if ((c & 0x80) == 0x00) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + len > text.length()) len = 1; // обрезанный символ — защита
    cur += text.substring(i, i + len);
    count++;
    i += len;
    if (count >= maxChars) {
      size_t sp = cur.lastIndexOf(' ');
      if (sp > 0 && sp + 1 < cur.length()) {
        lines.push_back(cur.substring(0, sp)); cur = cur.substring(sp + 1);
      } else {
        lines.push_back(cur); cur = "";
      }
      count = cur.length();
    }
  }
  if (!cur.isEmpty()) lines.push_back(cur);
  return lines;
}

void displayResponse() { drawScreen(); }

void setResponse(const String& text) {
  g_response = text;
  g_lines = wrapText(text, CHARS_PER_LINE);
  g_scroll = 0;
  displayResponse();
}

void scrollResponse(int lines) {
  int32_t top = STATUS_Y + LINE_HEIGHT + 2;
  int32_t bottom = M5.Display.height() - 2;
  size_t linesPerScreen = ((size_t)(bottom - top)) / LINE_HEIGHT;
  if (linesPerScreen == 0) linesPerScreen = 1;
  size_t maxScroll = (g_lines.size() > linesPerScreen) ? g_lines.size() - linesPerScreen : 0;
  int next = (int)g_scroll + lines;
  if (next < 0) next = 0;
  if ((size_t)next > maxScroll) next = (int)maxScroll;
  g_scroll = (size_t)next;
  drawScreen();
}

// RMS последнего блока — uint64_t для суммы квадратов (переполнение)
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

// Звуковые сигналы (буззер через M5.Speaker)
void beep(int times) {
  for (int i = 0; i < times; i++) {
    M5.Speaker.tone(1000, 60);  // 1 кГц, 60 мс
    delay(120);
  }
}

// Экран записи: счётчик времени, анимация, индикатор уровня
void drawRecordingUI(uint32_t elapsedMs, int rms) {
  M5.Display.fillScreen(TFT_BLACK);
  drawHeader(); drawBattery();
  M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
  M5.Display.setCursor(0, STATUS_Y); M5.Display.print("Слушаю...");
  M5.Display.setCursor(0, STATUS_Y + LINE_HEIGHT);
  M5.Display.printf("%02d:%02d", (int)(elapsedMs / 60000), (int)((elapsedMs / 1000) % 60));
  // Индикатор уровня (полоса)
  int32_t w = M5.Display.width();
  int barW = (rms >= 3000) ? (int)(w - 4) : ((rms * (int)(w - 4)) / 3000);
  M5.Display.drawRect(2, BAR_Y, w - 4, BAR_H, TFT_WHITE);
  if (barW > 0) M5.Display.fillRect(2, BAR_Y, barW, BAR_H, TFT_GREEN);
  // Анимация: мигающий сектор слева
  if ((millis() / 300) % 2 == 0) M5.Display.fillCircle(10, STATUS_Y + 4, 3, TFT_YELLOW);
  M5.Display.display();
}

// Запись с микрофона (I2S, SPM1423). out — Raw PCM (16 бит, моно) на PSRAM.
// record() из M5Unified 0.3.1: bool record(uint8_t*, size_t array_len, uint32_t, bool);
// array_len — в БАЙТАХ (uint8-перегрузка). Асинхронная модель: record() ставит
// блок в очередь capture-задачи (макс. 2 слота); при отпускании ждём isRecording()==0
// с таймаутом, чтобы не зависнуть навсегда. Микрофон и буззер — один аудиопорт.
bool recordAudio(PsramVector& out) {
  if (g_recording) return false;  // защита от повторного старта
  g_recording = true;
  beep(1);  // сигнал о старте записи
  M5.Speaker.end();
  if (!M5.Mic.begin()) {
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
  size_t filled = 0, blockStart = 0;  // записали / начало последнего блока
  uint32_t start = millis();
  bool finish = false;
  while (!finish && (millis() - start) < MAX_RECORD_SECONDS * 1000UL) {
    // Кнопка A: повторное нажатие — завершить запись
    if (M5.BtnA.wasPressed()) finish = true;
    while (filled < maxBytes && M5.Mic.isRecording() < 2) {
      size_t chunk = maxBytes - filled;
      if (chunk > REC_BLOCK_BYTES) chunk = REC_BLOCK_BYTES;
      if (!M5.Mic.record(out.data() + filled, chunk, SAMPLE_RATE, false))
        break;  // слот занят — попробуем позже
      filled += chunk;
      blockStart = filled - chunk;
    }
    drawRecordingUI(millis() - start, computeRms(out.data() + blockStart, filled - blockStart));
    M5.update(); delay(8);
  }
  // Дождёмся завершения capture-задач с таймаутом (защита от зависания)
  uint32_t wstart = millis();
  while (M5.Mic.isRecording() > 0 && (millis() - wstart) < REC_FINISH_TIMEOUT_MS) {
    M5.update(); delay(2);
  }
  M5.Mic.end();
  M5.Speaker.begin();  // возвращаем буззер
  out.resize(filled);
  g_recording = false;
  if (filled < MIC_MIN_BYTES) {
    setResponse("Запись пуста — зажмите кнопку A дольше");
    return false;
  }
  return true;
}

// --- Вспомогательные функции аудио ---
static void putLE16(uint8_t* p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static void putLE32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = v >> 24;
}

// Добавляет 44-байтный заголовок WAV (PCM 16 бит, моно, SAMPLE_RATE)
void buildWav(const PsramVector& pcm, PsramVector& wav) {
  const uint32_t dataLen = (uint32_t)pcm.size();
  wav.resize(44 + dataLen);
  uint8_t* w = wav.data();
  memcpy(w + 0, "RIFF", 4); putLE32(w + 4, 36 + dataLen);
  memcpy(w + 8, "WAVE", 4); memcpy(w + 12, "fmt ", 4);
  putLE32(w + 16, 16);           // размер структуры fmt
  putLE16(w + 20, 1);            // PCM
  putLE16(w + 22, 1);            // 1 канал (моно)
  putLE32(w + 24, SAMPLE_RATE);  // частота
  putLE32(w + 28, SAMPLE_RATE * 2);  // битрейт
  putLE16(w + 32, 2);            // блок align
  putLE16(w + 34, 16);           // бит на образец
  memcpy(w + 36, "data", 4); putLE32(w + 40, dataLen);
  memcpy(w + 44, pcm.data(), dataLen);
}

// Проверка заголовка WAV: RIFF / WAVE / fmt  / data
bool isValidWavHeader(const PsramVector& wav) {
  if (wav.size() < 44) return false;
  const uint8_t* w = wav.data();
  return memcmp(w + 0, "RIFF", 4) == 0 && memcmp(w + 8, "WAVE", 4) == 0 &&
         memcmp(w + 12, "fmt ", 4) == 0 && memcmp(w + 36, "data", 4) == 0;
}

// Собирает multipart/form-data тело (бинарное WAV + модель) в PSRAM
PsramVector buildMultipartBody(const PsramVector& wav, const char* model) {
  PsramVector body;
  body.reserve(wav.size() + 512);
  auto add = [&](const char* s) { body.insert(body.end(), s, s + strlen(s)); };
  auto addB = [&](const char* s, size_t n) { body.insert(body.end(), s, s + n); };
  add("--"); addB(BOUNDARY, strlen(BOUNDARY));  // граница multipart
  add("\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n");
  add("Content-Type: audio/wav\r\n\r\n");
  body.insert(body.end(), wav.begin(), wav.end());  // бинарное аудио
  add("\r\n--"); addB(BOUNDARY, strlen(BOUNDARY));
  add("\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n");
  addB(model, strlen(model));                      // имя модели
  add("\r\n--"); addB(BOUNDARY, strlen(BOUNDARY)); add("--\r\n");  // конец
  return body;
}

// Общая смотра ошибок API (401/403/429/5xx)
String apiErrorString(const char* service, int httpCode, const String& body) {
  if (httpCode == 401) return String(service) + ": ошибка 401 — неверный API_KEY";
  if (httpCode == 403) return String(service) + ": ошибка 403 — доступ запрещён";
  if (httpCode == 429) return String(service) + ": ошибка 429 — превышен лимит";
  if (httpCode >= 500)  return String(service) + ": ошибка " + String(httpCode) + " — проблема на сервере";
  return String(service) + ": ошибка " + String(httpCode) + ": " + body.substring(0, 80);
}

// Настройка TLS-клиента: проверка сертификата. Если rootCA не задан —
// временно insecure (только прототип), с предупреждением в Serial (без ключей).
void configureTLS(WiFiClientSecure& wcs, const char* service) {
  if (TLS_CA_CERT && TLS_CA_CERT[0] != '\0') {
    wcs.setCACert(TLS_CA_CERT);   // production: проверка сертификата
  } else {
    wcs.setInsecure();            // прототип: без проверки (НЕ для production)
    Serial.printf("[TLS] %s: CA не задан, временно insecure. Установите TLS_CA_CERT.\n", service);
  }
}

// Распознавание речи: WAV -> multipart/form-data POST в Groq
bool transcribeAudio(const PsramVector& pcm, String& text) {
  PsramVector wav;
  buildWav(pcm, wav);
  if (!isValidWavHeader(wav)) {
    g_lastError = "Ошибка: некорректный заголовок WAV";
    return false;
  }
  const char* service = "Groq";
  String url = String(GROQ_BASE_URL) + "/audio/transcriptions";
  WiFiClientSecure wcs;
  configureTLS(wcs, service);
  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос (STT)";
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(GROQ_API_KEY));
  PsramVector body = buildMultipartBody(wav, WHISPER_MODEL);
  int code = http.POST(body.data(), body.size());
  String resp = http.getString(); http.end();
  if (code < 0) {
    g_lastError = String(service) + " STT: ошибка сети/DNS: " + http.errorToString(code);
    return false;
  }
  if (code != 200) { g_lastError = apiErrorString(service, code, resp); return false; }
  DynamicJsonDocument doc(2048);
  if (deserializeJson(doc, resp)) {
    g_lastError = String(service) + " STT: некорректный JSON-ответ"; return false;
  }
  const char* t = doc["text"];
  if (!t || !*t) { g_lastError = String(service) + " STT: пустой ответ"; return false; }
  text = t;
  return true;
}

// Добавление сообщения в историю с ограничением HIST_MAX
void pushHistory(const String& role, const String& content) {
  if (content.isEmpty()) return;
  if (g_history.size() >= HIST_MAX) g_history.erase(g_history.begin());
  g_history.push_back({role, content});
}

// Генерация ответа: text -> JSON POST в Zexkora (/chat/completions).
// Собирает систему + историю + текущий вопрос. reasoning_content игнорируется.
bool chatWithAI(const String& question, String& answer) {
  const char* service = "Zexkora";
  String url = String(ZEXKORA_BASE_URL) + "/chat/completions";
  WiFiClientSecure wcs;
  configureTLS(wcs, service);
  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос (AI)";
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(ZEXKORA_API_KEY));
  http.addHeader("Content-Type", "application/json");
  // Буфер запроса в PSRAM (не на стеке — ESP32 ~8 КБ стека)
  PsramVector body; body.resize(4096);
  DynamicJsonDocument doc(4096);
  doc["model"] = CHAT_MODEL;
  JsonArray msgs = doc.createNestedArray("messages");  // messages — массив
  JsonObject m = msgs.add<JsonObject>();
  m["role"] = "system"; m["content"] = SYSTEM_PROMPT;
  // История контекста (без ключей/паролей)
  for (size_t i = 0; i < g_history.size(); i++) {
    JsonObject h = msgs.add<JsonObject>();
    h["role"] = g_history[i].role.c_str();
    h["content"] = g_history[i].content.c_str();
  }
  JsonObject m2 = msgs.add<JsonObject>();
  m2["role"] = "user"; m2["content"] = question.c_str();
  size_t n = serializeJson(doc, (char*)body.data(), body.size());
  if (n == 0) {
    http.end();
    g_lastError = String(service) + ": текст запроса слишком длинный";
    return false;
  }
  int code = http.POST(body.data(), n);  // реальная длина JSON
  String resp = http.getString(); http.end();
  if (code < 0) {
    g_lastError = String(service) + ": ошибка сети/DNS: " + http.errorToString(code);
    return false;
  }
  if (code != 200) { g_lastError = apiErrorString(service, code, resp); return false; }
  DynamicJsonDocument rdoc(8192);
  if (deserializeJson(rdoc, resp)) {
    g_lastError = String(service) + ": некорректный JSON-ответ"; return false;
  }
  const char* c = rdoc["choices"][0]["message"]["content"];
  if (!c || !*c) { g_lastError = String(service) + ": пустой ответ"; return false; }
  answer = c;
  return true;
}

// Общая обработка фразы: STT -> генерация ответа (с ограниченным повтором)
bool processUtterance(const PsramVector& pcm) {
  if (!WiFi.isConnected()) {  // сеть упала — одна попытка переподключиться
    if (!connectWiFi()) { setResponse("Нет сети Wi-Fi"); return false; }
  }
  setStatus("Распознаю...");
  String transcript;
  // Ограниченное количество попыток STT
  int attempts = 2;
  for (int i = 0; i < attempts; i++) {
    if (transcribeAudio(pcm, transcript)) break;
    if (i + 1 < attempts) { delay(1000); }  // пауза между попытками
  }
  if (transcript.isEmpty()) { setResponse(g_lastError); return false; }
  pushHistory("user", transcript);
  Serial.printf("[STT]  Распознано: %s\n", transcript.c_str());
  setStatus("Думаю...");
  String answer;
  // Ограниченное количество попыток чата
  for (int i = 0; i < attempts; i++) {
    if (chatWithAI(transcript, answer)) break;
    if (i + 1 < attempts) { delay(1000); }
  }
  if (answer.isEmpty()) { setResponse(g_lastError); return false; }
  pushHistory("assistant", answer);
  setStatus("Отвечаю");
  setResponse(answer);
  return true;
}

// Очистка истории диалога
void clearHistory() {
  g_history.clear();
  g_scroll = 0;
  setResponse("Диалог очищен");
}

// --- Энергосбережение: «сон» и пробуждение ---
void enterSleep() {
  Serial.println("[sleep] Экран и Wi-Fi отключены (сон)");
  M5.Display.setBrightness(0);  // выключаем панель
  WiFi.disconnect(true);        // снимаем с сети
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

// В сне слушаем кнопки: любое нажатие — пробуждение
void sleepLoop() {
  M5.update();
  if (M5.BtnA.wasPressed() || M5.BtnB.wasPressed() ||
      M5.BtnA.isPressed() || M5.BtnB.isPressed()) {
    wakeUp();
  }
}

void setup() {
  Serial.begin(115200); Serial.println();
  Serial.println("[init] M5StickC Plus2 — AI-ассистент");
  auto cfg = M5.config();  // стандартная конфигурация M5Unified
  M5.begin(cfg);           // дисплей, кнопки, буззер
  M5.Display.setRotation(1);  // 135 x 240
  M5.Display.setBrightness(255);
  // NOTE: в M5Unified 0.3.1 M5.Lcd существует, но используем M5.Display.
  M5.Display.setTextWrap(true); M5.Display.setTextSize(1);
  M5.Speaker.setVolume(255);  // громкость буззера
  // Настройка микрофона: 16 кГц — оптимально для Whisper
  auto mcfg = M5.Mic.config(); mcfg.sample_rate = SAMPLE_RATE; M5.Mic.config(mcfg);
  g_lastActivity = millis();
  setStatus("Wi-Fi...");
  if (connectWiFi()) {
    setStatus("Готов");
  } else {
    setStatus("Нет Wi-Fi");
    setResponse("Не удалось подключиться к Wi-Fi\nПроверьте SSID и пароль");
  }
}

void loop() {
  static uint32_t btnBStart = 0;
  static bool btnBHeld = false;
  M5.update();  // обновление кнопок и динамики буззера
  switch (g_state) {
  case ST_SLEEP:
    sleepLoop();
    break;
  case ST_IDLE: {
    // Авто-переподключение при потере сети (раз в 30 с)
    static uint32_t lastWifiTry = 0;
    if (!WiFi.isConnected() && millis() - lastWifiTry > WIFI_RETRY_MS) {
      lastWifiTry = millis();
      if (connectWiFi()) setStatus("Готов");
    }
    // Кнопка A: старт/стоп записи (короткое/повторное нажатие)
    if (M5.BtnA.isPressed()) {
      if (!g_recording) {
        g_lastActivity = millis();
        g_state = ST_RECORDING;
        PsramVector audio;  // буфер записи на PSRAM
        if (recordAudio(audio)) {
          g_state = ST_SENDING;
          if (processUtterance(audio)) beep(2);  // успех — два гудка
          else beep(3);                         // ошибка — три гудка
        } else {
          beep(3);
        }
        g_state = ST_IDLE;
        g_lastActivity = millis();
      }
    }
    // Кнопка B: прокрутка (короткое) + очистка диалога (удержание)
    if (M5.BtnB.isPressed()) {
      if (!btnBHeld) { btnBHeld = true; btnBStart = millis(); }
      else if (millis() - btnBStart >= BTN_LONGPRESS_MS) {
        clearHistory();
        btnBHeld = false; btnBStart = 0;
      }
    } else {
      if (btnBHeld) {
        // отпустили без удержания — прокрутка
        if (millis() - btnBStart < BTN_LONGPRESS_MS && !g_lines.empty()) {
          scrollResponse(2);
        }
        btnBHeld = false; btnBStart = 0;
      }
    }
    // Энергосбережение: сон после длительного бездействия
    if (millis() - g_lastActivity > IDLE_SLEEP_MS) { enterSleep(); }
    break;
  }
  default:
    // ST_RECORDING / ST_SENDING управляются блокирующими вызовами
    break;
  }
}
