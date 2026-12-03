/* ============================================================================
 *  M5StickC Plus2 — голосовой AI-ассистент
 *  (объединение распознавания речи whisper-1 и чат-модели gpt-4o-mini
 *   по API, совместимому с OpenAI Chat Completions / Audio Transcriptions)
 * ==========================================================================
 *  Аппаратное обеспечение:
 *    - Плата M5StickC Plus2 (ESP32-PICO-V3-02, 8 МБ Flash, 2 МБ PSRAM)
 *    - Дисплей 1.14" TFT LCD (ST7789v2), 135 x 240
 *    - Микрофон SPM1423 (цифровой, I2S)
 *    - Кнопки: A (M5), B (боковая), C (кнопка питания — не используется)
 *    - Встроенный пассивный буззер (запитывается через M5.Speaker)
 *    - Wi-Fi 2.4 ГГц
 *
 *  Библиотеки (Arduino IDE → Программы → Управление библиотеками):
 *    - M5Stack  — мета-библиотека M5Stack (включает M5Unified, M5GFX
 *                 и M5StickCPlus2, нужный нам заголовок M5StickCPlus2.h)
 *    - ArduinoJson (6.x или 7.x) — сборка/разбор JSON
 *    - base64 не нужна — кодирование Base64 встроено в скетч (в резерве).
 *
 *  Схема работы:
 *    1. При старте подключается к Wi-Fi (константы в начале скетча).
 *    2. Удержание кнопки A — запись голоса с микрофона (I2S, 16 кГц, 16 бит).
 *       На экране — статус «Recording» и индикатор уровня сигнала.
 *    3. Отпускание A — остановка записи и отправка в API:
 *         a) WAV → /audio/transcriptions (модель whisper-1) → текст;
 *         b) текст → /chat/completions (модель gpt-4o-mini) → ответ.
 *    4. Ответ выводится на экран с переносом строк (setTextWrap) и
 *       прокруткой кнопкой B.
 *    5. Буззер сигналит: старт записи / успешная отправка / ошибка.
 *    6. Через IDLE_SLEEP_MS мап бездействия — «сон»: экран и Wi-Fi
 *       отключаются; любое нажатие кнопки пробуждает устройство.
 *
 *  Принцип работы записи (M5Unified 0.3.x): микрофон обслуживается
 *  собственной задачей (capture-task). record() НЕ блокирует — он
 *  ставит в очередь запрос на запись одного блока; когда блок
 *  заполняется, звучит обратный вызов и слот становится свободным.
 *  Поэтому мы поочерёдно помечаем блоки в буфере в очередь (максимум
 *  2 одновременно — isRecording() < 2), а при отпускании кнопки
 *  ждём, пока все поставленные блоки не запишутся (isRecording() == 0).
 *  Это позволяет не создавать «сломанных» статических буферов: один
 *  динамический буфер на PSRAM занимает ровно размер записи.
 * ========================================================================== */

#include <M5StickCPlus2.h>   // периферия M5StickC Plus2 (M5Unified + M5GFX)
#include <WiFi.h>            // Wi-Fi
#include <HTTPClient.h>      // HTTP/HTTPS-запросы
#include <WiFiClientSecure.h> // TLS-клиент
#include <ArduinoJson.h>     // JSON
#include <vector>
#include <string>
#include <cmath>
#include <cstring>
#include <new>
#include <esp_heap_caps.h>   // heap_caps_malloc (PSRAM)

/* ============================================================================
 *  КОНФИГУРАЦИЯ — меняем здесь
 * ========================================================================== */

// Сеть Wi-Fi
const char* WIFI_SSID     = "YOUR_SSID";          // имя сети
const char* WIFI_PASSWORD = "YOUR_PASSWORD";      // пароль сети

// Ключ API (Bearer). Например, ключ OpenAI: sk-...
const char* API_KEY = "sk-YOUR-API-KEY";

// Базовый URL API (совместимый с OpenAI).
// По умолчанию — официальный эндпоинт. Можно указать прокси/альтернативу:
//   например "https://api.openai.com/v1" или ваш self-hosted эндпоинт.
const char* API_BASE_URL = "https://api.openai.com/v1";

// Модели
const char* WHISPER_MODEL = "whisper-1";           // распознавание речи
const char* CHAT_MODEL    = "gpt-4o-mini";         // чат-модель для ответа

// Системная промпт-команда для ассистента.
// ВНИМАНИЕ: встроенный шрифт дисплея поддерживает только латиницу.
// Поэтому по умолчанию просим короткие ответы на английском — так ответ
// правильно отобразится. Если нужны русскоязычные ответы, добавьте
// кириллический шрифт (M5GFX поддерживает кастомные шрифты через
// StickCP2.Display.setFont()) и уберите фразу про английский.
const char* SYSTEM_PROMPT =
    "You are a concise voice assistant. Answer the user's question briefly, "
    "in plain language, at most 2-3 short sentences.";

/* ============================================================================
 *  ПАРАMETРЫ ЗАПИСИ / СЕТИ / ЭНЕРГОСБЕРЕЖЕНИЯ
 * ========================================================================== */

constexpr uint32_t SAMPLE_RATE      = 16000;      // частота дискретизации (Гц) — оптимально для whisper
constexpr size_t   REC_BLOCK_BYTES  = 1024;       // размер одного блока записи (512 образцов)
constexpr uint32_t MAX_RECORD_SECONDS = 10;       // максимум записи, с (10 с = 320 КБ PCM)
constexpr uint32_t HTTP_TIMEOUT_MS  = 60000;      // таймаут HTTP-запроса (мс)
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000; // таймаут подключения Wi-Fi
constexpr uint32_t IDLE_SLEEP_MS    = 60000;      // «сон» после 60 с бездействия
constexpr uint32_t MIC_MIN_BYTES    = SAMPLE_RATE / 4; // минимальная длина записи (0.25 с)

// Если TRUE — отправка аудио в JSON (base64) вместо multipart/form-data.
// Официальный API OpenAI принимает только multipart, поэтому по умолчанию
// FALSE. Включайте, если ваш прокси-эндпоинт принимает JSON с base64.
constexpr bool USE_WHISPER_VIA_JSON = false;

// Разметка экрана (135 x 240, поворот 1)
constexpr int HEADER_Y   = 0;
constexpr int STATUS_Y   = 10;
constexpr int RESPONSE_Y = 24;    // первый ряд ответа
constexpr int LINE_HEIGHT = 13;   // шаг между рядами (шрифт 8 пикселей + отступ)
constexpr size_t CHARS_PER_LINE = 22; // символов в ряду (шрифт 6x8: 135/6 ≈ 22)

// Разделитель multipart/form-data
static const char BOUNDARY[] = "----M5StickCPlus2AIBoundary";

/* ============================================================================
 *  СОСТОЯНИЯ УСТРОЙСТВА И ГЛАВНЫЕ ПЕРЕМЕННЫЕ
 * ========================================================================== */

enum AppState { ST_IDLE, ST_RECORDING, ST_SENDING, ST_SLEEP };
static AppState g_state = ST_IDLE;

static String   g_status;        // текст статуса на экране («Ready», «Sending...»)
static String   g_response;      // текст ответа ассистента / сообщения об ошибке
static String   g_lastError;     // последняя ошибка (для отладки по Seriалу)
static std::vector<String> g_lines; // разбитый на ряды ответ
static size_t   g_scroll = 0;    // сдвиг ответа при прокрутке (в рядах)
static uint32_t g_lastActivity = 0; // мгновение последнего действия (для сна)

/* ============================================================================
 *  АЛЛОКАТОР ДИНАМИЧЕСКИХ БУФЕРОВ, ПРЕДПОЧИТАЮЩИЙ PSRAM
 *  (ESP32-PICO-V3-02 имеет 2 МБ PSRAM; большой буфер записи
 *   не должен плодиться в «внутреннем» стеке/HEAP, иначе будет OOM)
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
bool   sendToAPI(const PsramVector& pcm);
void   displayResponse();
void   setResponse(const String& text);
void   setStatus(const String& text);
void   drawScreen();
void   drawRecordingUI(uint32_t elapsedMs, int rms);
void   drawHeader();
void   scrollResponse(int lines);
void   beep(int times);
int    computeRms(const uint8_t* data, size_t len);
std::vector<String> wrapText(const String& text, size_t maxChars);
String base64Encode(const uint8_t* data, size_t len);
void   buildWav(const PsramVector& pcm, PsramVector& wav);
PsramVector buildMultipartBody(const PsramVector& wav, const char* model);
void   enterSleep();
void   wakeUp();
void   sleepLoop();
bool   whisperTranscription(const PsramVector& pcm, String& text);
bool   chatCompletion(const String& question, String& answer);
String apiErrorString(int httpCode, const String& body);

/* ============================================================================
 *  ПОДКЛЮЧЕНИЕ К Wi-Fi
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
 *  out — буфер, в который будет записаны Raw PCM-данные (16 бит, моно,
 *       little-endian). Возвращает true, если запись успешна.
 * ========================================================================== */
bool recordAudio(PsramVector& out) {
  // Микросфон и спикер/буззер на этой плате используют один и тот же
  // аудиопорт — их нельзя использовать одновременно (см. официальный
  // пример mic.ino). Поэтому сначала останавливаем спикер.
  if (!StickCP2.Mic.isEnabled()) {
    setResponse("Микрофон недоступен");
    return false;
  }

  // 1) Короткий звук — сигнал о начале записи.
  beep(1);

  StickCP2.Speaker.end();
  if (!StickCP2.Mic.begin()) {
    StickCP2.Speaker.begin(); // возвращаем спикер
    setResponse("Не удалось запустить микрофон");
    return false;
  }

  // 2) Выделяем буфер для записи (PSRAM), если он ещё не выделен.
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
  size_t filled = 0;          // уже поставлено в очередь байт
  size_t blockStart = 0;      // начало последнего поставленного блока
  uint32_t start = millis();

  while (StickCP2.BtnA.isPressed() &&
         (millis() - start) < MAX_RECORD_SECONDS * 1000UL) {
    // Блок считается «свободным», если capture-задача не занята
    // двумя буферами одновременно.
    while (filled < maxBytes && StickCP2.Mic.isRecording() < 2) {
      size_t chunk = maxBytes - filled;
      if (chunk > REC_BLOCK_BYTES) chunk = REC_BLOCK_BYTES;
      if (!StickCP2.Mic.record(out.data() + filled, chunk, SAMPLE_RATE, false))
        break; // слот занят — попробуем позже
      filled += chunk;
      blockStart = filled - chunk;
    }
    // Индикатор уровня сигнала и анимация на экране
    drawRecordingUI(millis() - start, computeRms(out.data() + blockStart,
                                                 filled - blockStart));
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

  out.resize(filled); // итоговая длина записи (буфер остаётся на PSRAM)

  if (filled < MIC_MIN_BYTES) {
    setResponse("Запись пуста — зажмите кнопку A дольше");
    return false;
  }
  return true;
}

/* ============================================================================
 *  ОТПРАВКА В API: распознавание речи → чат → ответ
 *  pcm — Raw PCM-данные с микрофона. Возвращает true при успехе.
 * ========================================================================== */
bool sendToAPI(const PsramVector& pcm) {
  // Если сеть упала — один раз попытаемся переподключиться.
  if (!WiFi.isConnected()) {
    if (!connectWiFi()) {
      setResponse("Нет сети Wi-Fi");
      return false;
    }
  }

  // 1) Распознавание речи (whisper-1) → текст
  setStatus("Sending...");
  String transcript;
  if (!whisperTranscription(pcm, transcript)) {
    setResponse(g_lastError);
    return false;
  }
  Serial.printf("[ASR] Распознано: %s\n", transcript.c_str());

  // 2) Отправка текста в чат-модель → ответ
  setStatus("Thinking...");
  String answer;
  if (!chatCompletion(transcript, answer)) {
    setResponse(g_lastError);
    return false;
  }

  setStatus("Ready");
  setResponse(answer); // формирует и выводит ответ на экран
  return true;
}

/* ============================================================================
 *  РАСПОЗНАВАНИЕ РЕЧИ — POST /audio/transcriptions (multipart/form-data)
 * ========================================================================== */
bool whisperTranscription(const PsramVector& pcm, String& text) {
  // Собираем корректный WAV (44-байтный заголовок + PCM).
  PsramVector wav;
  buildWav(pcm, wav);

  String url = String(API_BASE_URL) + "/audio/transcriptions";

  WiFiClientSecure wcs;
  wcs.setInsecure(); // для прототипа пропускаем проверку сертификата.
                     // Для «прод»-версій используйте wcs.setCACert(rootCA).

  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос";
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(API_KEY));

#if USE_WHISPER_VIA_JSON
  // Альтернативный путь: эндпоинты, принимающие JSON с base64 аудио.
  String b64 = base64Encode(wav.data(), wav.size());
  String body = "{\"model\":\"" + String(WHISPER_MODEL) + "\",\"file\":\"" +
                b64 + "\"}";
  int code = http.POST(body);
#else
  // Стандартный путь: multipart/form-data с бинарным WAV.
  PsramVector body = buildMultipartBody(wav, WHISPER_MODEL);
  int code = http.POST(body.data(), body.size()); // POST(payload, size)
#endif

  String resp = http.getString();
  http.end();

  if (code < 0) {
    g_lastError = "Ошибка сети (ASR): " + http.errorToString(code);
    return false;
  }
  if (code != 200) {
    g_lastError = apiErrorString(code, resp);
    return false;
  }

  DynamicJsonDocument doc(2048);
  if (deserializeJson(doc, resp)) {
    g_lastError = "Некорректный ответ сервиса распознавания";
    return false;
  }
  const char* t = doc["text"];
  if (!t || !*t) {
    g_lastError = "Пустой ответ сервиса распознавания";
    return false;
  }
  text = t;
  return true;
}

/* ============================================================================
 *  ЧАТ-КОМПЛЕКТ — POST /chat/completions (JSON)
 * ========================================================================== */
bool chatCompletion(const String& question, String& answer) {
  String url = String(API_BASE_URL) + "/chat/completions";

  WiFiClientSecure wcs;
  wcs.setInsecure();

  HTTPClient http;
  if (!http.begin(wcs, url)) {
    g_lastError = "Не удалось начать HTTP-запрос";
    return false;
  }
  http.setTimeout(HTTP_TIMEOUT_MS);
  http.addHeader("Authorization", "Bearer " + String(API_KEY));
  http.addHeader("Content-Type", "application/json");

  // Сборка тела запроса через ArduinoJson
  DynamicJsonDocument doc(4096);
  doc["model"] = CHAT_MODEL;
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
    g_lastError = "Текст запроса слишком длинный";
    return false;
  }

  int code = http.POST(String(buf));
  String resp = http.getString();
  http.end();

  if (code < 0) {
    g_lastError = "Ошибка сети (API): " + http.errorToString(code);
    return false;
  }
  if (code != 200) {
    g_lastError = apiErrorString(code, resp);
    return false;
  }

  DynamicJsonDocument rdoc(8192);
  if (deserializeJson(rdoc, resp)) {
    g_lastError = "Некорректный ответ ассистента";
    return false;
  }
  const char* c = rdoc["choices"][0]["message"]["content"];
  if (!c || !*c) {
    g_lastError = "Пустой ответ ассистента";
    return false;
  }
  answer = c;
  return true;
}

/* ============================================================================
 *  ОТВЕТЫ ОБЩЕЙ ОШИБКИ API (401/429/5xx)
 * ========================================================================== */
String apiErrorString(int httpCode, const String& body) {
  if (httpCode == 401) return "Ошибка 401: неверный API_KEY";
  if (httpCode == 403) return "Ошибка 403: доступ запрещён";
  if (httpCode == 429) return "Ошибка 429: превышен лимит запросов";
  if (httpCode >= 500)  return "Ошибка " + String(httpCode) + ": проблема на сервере";
  return "Ошибка API [" + String(httpCode) + "]: " + body.substring(0, 100);
}

/* ============================================================================
 *  ВЫВОД ОТВЕТА НА ЭКРАН (с переносом строк и прокруткой)
 * ========================================================================== */

// Сохраняет текст ответа, разбивает на ряды и перерисовывает экран.
void setResponse(const String& text) {
  g_response = text;
  g_lines = wrapText(text, CHARS_PER_LINE);
  g_scroll = 0;
  displayResponse();
}

// Рисует текущий ответ (или статус) на экране.
void displayResponse() {
  drawScreen();
}

// Заголовок наверху экрана.
void drawHeader() {
  StickCP2.Display.setTextSize(1);
  StickCP2.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  StickCP2.Display.setCursor(0, HEADER_Y);
  StickCP2.Display.print("AI Assistant");
}

// Простой статус (можно менять без перерисовки ответа).
void setStatus(const String& text) {
  g_status = text;
  drawScreen();
}

// Полная отрисовка экрана: заголовок, статус, строки ответа.
void drawScreen() {
  StickCP2.Display.startWrite();
  StickCP2.Display.fillScreen(TFT_BLACK);

  drawHeader();

  // Статусная строка (жёлтый цвет)
  if (!g_status.isEmpty()) {
    StickCP2.Display.setTextSize(1);
    StickCP2.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
    StickCP2.Display.setCursor(0, STATUS_Y);
    StickCP2.Display.print(g_status.c_str());
  }

  // Строки ответа (прокрутка g_scroll рядов вверх)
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

// Сдвигает ответ на `lines` рядов вверх (кнопка B), без выхода за пределы.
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

// Экран записи: статус, счётчик времени, индикатор уровня и анимация.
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

  // Индикатор уровня сигнала (зелёная заполненная часть)
  int barW = (rms >= 3000) ? 110 : ((rms * 110) / 3000);
  StickCP2.Display.drawRect(0, 40, 110, 10, TFT_WHITE);
  if (barW > 0)
    StickCP2.Display.fillRect(2, 42, barW, 6, TFT_GREEN);

  // Бегущая крупица — простая анимация «загрузки»
  if ((millis() / 400) % 2 == 0)
    StickCP2.Display.fillCircle(120, 20, 4, TFT_YELLOW);

  StickCP2.Display.display();
}

// Разбивает текст на ряды по maxChars символов (простой перенос по словам).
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

// Кодирование Base64 (используется только при USE_WHISPER_VIA_JSON).
String base64Encode(const uint8_t* data, size_t len) {
  static const char b64[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    uint32_t n = (uint32_t)data[i] << 16;
    if (i + 1 < len) n |= (uint32_t)data[i + 1] << 8;
    if (i + 2 < len) n |= (uint32_t)data[i + 2];
    out += b64[(n >> 18) & 0x3F];
    out += b64[(n >> 12) & 0x3F];
    out += (i + 1 < len) ? b64[(n >> 6) & 0x3F] : '=';
    out += (i + 2 < len) ? b64[n & 0x3F] : '=';
  }
  return out;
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
  putLE32(w + 16, 16);          // размер структуры fmt
  putLE16(w + 20, 1);           // PCM
  putLE16(w + 22, 1);           // 1 канал (моно)
  putLE32(w + 24, SAMPLE_RATE); // частота
  putLE32(w + 28, SAMPLE_RATE * 2); // битрейт (16 бит * 1 канал)
  putLE16(w + 32, 2);           // блок align
  putLE16(w + 34, 16);          // бит на образец
  memcpy(w + 36, "data", 4);
  putLE32(w + 40, dataLen);
  memcpy(w + 44, pcm.data(), dataLen);
}

// Собирает multipart/form-data тело запроса (бинарное WAV + модель).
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
  if (!WiFi.isConnected()) connectWiFi(); // возврата к сети
  setStatus("Ready");
  g_state = ST_IDLE;
  g_lastActivity = millis();
}

// В сне просто слушаем кнопки: любое нажатие — пробуждение.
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
  Serial.println("[init] M5StickC Plus2 — голосовой AI-ассистент");

  auto cfg = M5.config();          // стандартная конфигурация M5Unified
  StickCP2.begin(cfg);             // инициализация дисплея, кнопок, спикера

  StickCP2.Display.setRotation(1); // 135 x 240
  StickCP2.Display.setBrightness(255);
  M5.Lcd.setTextWrap(true);        // перенос строк (как требует задача)
  StickCP2.Display.setTextSize(1);
  StickCP2.Speaker.setVolume(255); // громкость буззера

  // Настройка микрофона: 16 кГц — оптимально для whisper
  auto mcfg = StickCP2.Mic.config();
  mcfg.sample_rate = SAMPLE_RATE;
  StickCP2.Mic.config(mcfg);

  g_lastActivity = millis();
  setStatus("WiFi...");

  // Подключение к сети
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
    // Удержание кнопки A — запись и отправка.
    if (StickCP2.BtnA.isPressed()) {
      g_lastActivity = millis();
      g_state = ST_RECORDING;

      PsramVector audio; // буфер на PSRAM (размер — по записи)
      if (recordAudio(audio)) {
        g_state = ST_SENDING;
        if (sendToAPI(audio)) {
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
