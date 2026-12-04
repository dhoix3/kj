/* ============================================================================
 *  M5StickC Plus2 — голосовой AI-ассистент (два провайдера)
 *  STT:  WAV -> Groq    /audio/transcriptions (WHISPER_MODEL) -> текст
 *  Чат:  текст -> Zexkora /chat/completions (CHAT_MODEL)     -> ответ
 *  ESP32-PICO-V3-02 (2 МБ PSRAM), ST7789v2 135x240, микрофон SPM1423 (I2S),
 *  кнопки A/B, буззер. M5Unified 0.3.1 (объект M5), M5GFX 0.3.1,
 *  ArduinoJson 7.x, Arduino-ESP32 core 3.3.x.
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
#include <esp_heap_caps.h> // heap_caps_malloc (PSRAM)
#include <esp_memory_utils.h>  // esp_ptr_external_ram — проверка принадлежности указателя внешней PSRAM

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

// --- TLS: корневой сертификат (обязательно для production) ---
// Заполните rootCA PEM-строкой (например, DigiCert/Let's Encrypt).
// Пустое значение = ПОДСТАВКА ОШИБКИ КОНФИГУРАЦИИ при использовании API
// (безопасность: проверка сертификата НЕ отключается silently).
String TLS_CA_CERT = "";   // заполните PEM rootCA; пустое = ошибка конфигурации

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
constexpr uint32_t RETRY_DELAY_MS = 1200;                // пауза между повторами запроса
constexpr uint32_t REC_STALL_MS = 3000;                  // таймаут без прогресса записи (блок не освобождается)
// Мин. запись: 0.25 с. SAMPLE_RATE * sizeof(int16_t) / 4 = 16000*2/4 = 8000 байт
constexpr uint32_t MIC_MIN_BYTES = SAMPLE_RATE * sizeof(int16_t) / 4; // 0.25 с

// Разметка экрана (используются реальные размеры дисплея)
constexpr int HEADER_H = 14, STATUS_Y = 16, BAR_Y = 22, BAR_H = 6;
constexpr int LINE_HEIGHT = 13, MARGIN_X = 0;
constexpr size_t CHARS_PER_LINE = 22;   // 135 / 6 ≈ 22 (шрифт 6x8)
constexpr uint8_t HIST_MAX = 10;        // макс. сообщений в истории диалога
constexpr size_t HIST_MSG_MAX = 500;    // макс. байт в одном сообщении истории (ограничение памяти)
constexpr size_t JSON_BUF_MAX = 4096;  // буфер сериализации JSON (динамический, не фиксированный)
static const char BOUNDARY[] = "----M5StickCPlus2Boundary";

// Состояния и глобальные переменные
enum AppState { ST_IDLE, ST_RECORDING, ST_SENDING, ST_SLEEP };
AppState g_state = ST_IDLE;
String   g_status, g_response, g_lastError;
std::vector<String> g_lines;   // ответ, разбитый на ряды
size_t   g_scroll = 0;         // сдвиг при прокрутке (в рядах)
uint32_t g_lastActivity = 0;   // мгновение последнего действия
bool     g_recording = false;  // флаг активной записи (защита от повтора)
bool     g_tlsError = false;   // ошибка конфигурации TLS (CA не задан)

int      g_lastHttpCode = -1;  // последний HTTP-код (-1 = ошибка сети): для политики повторов

// История диалога: каждое сообщение = {role, content}. Не хранит ключи/пароли.
struct Msg { String role; String content; };
std::vector<Msg> g_history;

// Аллокатор, предпочитающий PSRAM: WAV и multipart-тело не должны
// плодиться во внутреннем HEAP ESP32 — иначе OOM.
// MALLOC_CAP_SPIRAM гарантирует именно PSRAM; если она недоступна — fallback 8BIT.
struct PsramAllocator {
  using value_type = uint8_t;
  PsramAllocator() = default;
  PsramAllocator(const PsramAllocator&) = default;
  template <class U> struct rebind { using other = PsramAllocator; };
  static bool psramOk() {
    // Проверка доступности PSRAM: пробуем выделить небольшой кусочек с
    // MALLOC_CAP_SPIRAM — если PSRAM не инициализирована, вернётся nullptr.
    // Проверка принадлежности выделенного указателя к внешней RAM — через
    // esp_ptr_external_ram() (совместимый API ESP-IDF/Arduino-ESP32 3.x,
    // заменяет устаревший heap_caps_check_capability).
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

// --- Запись микрофона: 2-слотный стейк-коин + callback ---
PsramVector* g_recOut = nullptr;    // накопитель (PSRAM)
PsramVector* g_recStage = nullptr;  // буфер стадии 2 × REC_BLOCK_BYTES (PSRAM)
size_t     g_recMax = 0;
std::atomic<uint32_t> g_recReady{0};      // байт скопировано в накопитель (callback)
std::atomic<uint8_t>   g_recStageFree{0b11}; // свободные этапы стадии (битовый mask)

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
// Ширина/высота после setRotation(1): 135 x 240. Используем реальные размеры.
int32_t g_dispW = 135, g_dispH = 240;
void syncDisplaySize() { g_dispW = M5.Display.width(); g_dispH = M5.Display.height(); }

// Количество символов в строке для реальной ширины дисплея.
// Использует мерную строку 10 символов — стабильная оценка ширины символа.
size_t computeCharsPerLine() {
  int32_t w = g_dispW;
  if (w <= 0) return CHARS_PER_LINE;  // fallback, если размеры неизвестны
  M5.Display.setTextSize(1);  // текущий размер шрифта
  int w10 = M5.Display.textWidth("MMMMMMMMMM");  // 10 символов — стабильная оценка
  if (w10 <= 0) return CHARS_PER_LINE;
  int cw = w10 / 10;  // приблизительная ширина символа
  if (cw <= 0) return CHARS_PER_LINE;
  size_t n = (size_t)((w - (int32_t)MARGIN_X * 2) / cw);
  if (n < 8) n = 8;    // минимум — строка не должна быть пустой
  if (n > 64) n = 64;  // безопасный максимум
  return n;
}

void drawHeader() {
  M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setCursor(0, 2); M5.Display.print("AI Assistant");
  // Индикатор Wi-Fi справа: выравниваем по правому краю по ширине текста
  int32_t w = g_dispW;
  if (WiFi.isConnected()) {
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.setCursor(w - 26, 2); M5.Display.print("WiFi");  // "WiFi" = 4 симв.
  } else {
    M5.Display.setTextColor(TFT_RED, TFT_BLACK);
    M5.Display.setCursor(w - 8, 2); M5.Display.print("!");     // "!" = 1 симв.
  }
}

void drawBattery() {
  // Индикатор заряда в правом верхнем углу (ниже header), без обрезки
  int32_t w = g_dispW;
  int32_t lvl = M5.Power.getBatteryLevel(); // -1 = нет батареи / неподдерж.
  M5.Display.setTextSize(1);
  if (lvl < 0) {
    M5.Display.setTextColor(TFT_GRAY, TFT_BLACK);
    M5.Display.setCursor(w - 24, 14); M5.Display.print("USB");  // "USB" = 3 симв.
  } else {
    M5.Display.setTextColor(lvl < 20 ? TFT_RED : (lvl < 50 ? TFT_YELLOW : TFT_GREEN), TFT_BLACK);
    M5.Display.setCursor(w - 26, 14); M5.Display.printf("%3d%%", (int)lvl);  // макс 5 симв.
  }
}

void drawScreen() {
  M5.Display.fillScreen(TFT_BLACK);
  drawHeader(); drawBattery();
  if (!g_status.isEmpty()) { // строка статуса (ниже индикаторов)
    M5.Display.setTextSize(1); M5.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
    M5.Display.setCursor(0, STATUS_Y); M5.Display.print(g_status.c_str());
  }
  // Ряды ответа с прокруткой, с учётом реального высоты дисплея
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

// UTF-8-aware разбиение: работает по кодовым точкам, не по байтам (кириллица).
// Подсчитывает символы (кодовые точки), корректно обрабатывает пробелы и
// переводы строки, не обрезает многобайтовые символы пополам.
static size_t utf8CharLen(uint8_t c) {
  return (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0) ? 2 : ((c & 0xF0) == 0xE0) ? 3 : 4;
}

size_t utf8Len(const String& s) {
  size_t n = 0;
  for (size_t i = 0; i < s.length(); ) {
    size_t len = utf8CharLen((uint8_t)s[i]);
    if (i + len > s.length()) len = 1;  // защита от обрезанного символа
    i += len; n++;
  }
  return n;
}

// Обрезка строки до maxBytes БАЙТ без разрыва UTF-8-символа.
// Учитывает длину в БАЙТАХ (не в символах): накапливает целые кодовые точки,
// пока следующий символ укладывается в maxBytes — не разрезает многобайтовые
// символы (кириллица = 2 Б, эмодзи = 4 Б). Если в окне maxBytes нет ни одного
// целого символа — возвращает пустую строку.
String utf8TrimBytes(const String& s, size_t maxBytes) {
  size_t i = 0;
  while (i < s.length()) {
    size_t len = utf8CharLen((uint8_t)s[i]);
    if (i + len > s.length()) break;  // обрезанный символ в конце — игнорируем
    if (i + len > maxBytes) break;    // следующий символ не влезает — стоп
    i += len;
  }
  return s.substring(0, i);
}

std::vector<String> wrapText(const String& text, size_t maxChars) {
  std::vector<String> lines;
  if (maxChars == 0) return lines;
  String cur;
  size_t curLen = 0;  // количество кодовых точек в cur
  for (size_t i = 0; i < text.length(); ) {
    size_t len = utf8CharLen((uint8_t)text[i]);
    if (i + len > text.length()) len = 1;  // защита от обрезанного символа
    uint8_t c = (uint8_t)text[i];
    // Перевод строки — завершаем текущую строку явно
    if (c == '\n') {
      if (!cur.isEmpty()) { lines.push_back(cur); cur = ""; curLen = 0; }
      else lines.push_back("");  // пустая строка при consecutive newlines
      i += len; continue;
    }
    cur += text.substring(i, i + len);
    curLen++;
    i += len;
    if (curLen >= maxChars) {
      // Перенос по пробелу, но не на первом символе строки.
      // NOTE: lastIndexOf возвращает int; -1 = пробел не найден — обязательно
      // брать в int, иначе -1 как size_t превращается в SIZE_MAX и spoofing
      // условия (проверка sp > 0 даст true).
      int sp = cur.lastIndexOf(' ');
      if (sp > 0 && (size_t)(sp + 1) < cur.length()) {
        lines.push_back(cur.substring(0, (size_t)sp));
        cur = cur.substring((size_t)(sp + 1));
        curLen = utf8Len(cur);  // пересчитаем символы после переноса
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
  int32_t w = g_dispW;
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
// блок в очередь capture-задачи (макс. 2 слота). Блок записывается фоновой
// задачей и становится безопасным для чтения только после его завершения
// (слот освобождается, isRecording() уменьшается). Читаем буфер ТОЛЬКО по
// подтверждённым блокам — иначе читаем недописанные/нулевые данные.
// Микрофон и буззер — один аудиопорт.
// Вызывается capture-задачей, когда переданный record() буфер полностью
// записан: с этого момента данные в data безопасны для чтения. callback
// копирует данные в накопитель и освобождает этап стадии. Не выполняет
// тяжёлой работы и не блокируется — только memcpy и atomic-счётчики.
void micBufferRelease(void* args, void* data, size_t length) {
  (void)args;
  // Контракт M5Unified 0.3.1: callback вызывается capture-задачей, когда
  // переданный record() буфер заполнен. length > 0 всегда (record() с
  // array_len==0 возвращает false и callback не вызывается). Но если length==0
  // всё же пришёл (защита), этап освобождается БЕЗ копирования — иначе этап
  // останется занятым навсегда и запись зависнет. g_recOut/g_recStage проверя
  //ются до освобождения, чтобы не обращаться к обнулённым объектам.
  if (!g_recStage) return;
  // Явно проверяем оба допустимых адреса этапа. Если data не совпадает ни с
  // одним — это неизвестный указатель (не наш stage): НЕ освобождаем случайный
  // этап, чтобы не повредить состояние свободного буфера другого слота.
  const uint8_t* stage0 = g_recStage->data();
  const uint8_t* stage1 = g_recStage->data() + REC_BLOCK_BYTES;
  int half = -1;
  if ((const uint8_t*)data == stage0) half = 0;
  else if ((const uint8_t*)data == stage1) half = 1;
  if (half < 0) return;   // неизвестный указатель — игнорируем, этап не трогать
  if (length == 0 || !g_recOut) {
    // Нет данных (length==0) или накопитель обнулён — этап освобождаем,
    // данные не копируем. Не оставляем этап занятым.
    g_recStageFree.fetch_or((uint8_t)(1 << half), std::memory_order_acq_rel);
    return;
  }
  uint32_t ready = g_recReady.load(std::memory_order_relaxed);
  if (ready >= g_recMax || (size_t)ready + length > g_recMax) {
    // Защита от переполнения накопителя — блок игнорируется, этап освобождается.
  } else {
    memcpy(g_recOut->data() + ready, data, length);
    g_recReady.store(ready + (uint32_t)length, std::memory_order_release);
  }
  // Освобождаем этап стадии, который был передан в record().
  g_recStageFree.fetch_or((uint8_t)(1 << half), std::memory_order_acq_rel);
}

// Запись с микрофона (I2S, SPM1423). out — Raw PCM (16 бит, моно) на PSRAM.
// record() из M5Unified 0.3.1: bool record(uint8_t*, size_t array_len, uint32_t, bool);
// array_len — в БАЙТАХ (uint8-перегрузка). Асинхронная модель: record() ставит
// блок в очередь capture-задачи (макс. 2 слота). Блок записывается фоновой
// задачей и становится безопасным для чтения только после micBufferRelease().
// Главный цикл ни разу не читает буфер микрофона — только atomic-счётчики
// g_recReady / g_recStageFree. isRecording() (0/1/2) — счётчик занятых слотов,
// НЕ подтверждение готовности данных; готовность — это callback.
bool recordAudio(PsramVector& out) {
  if (g_recording) return false;  // защита от повторного старта
  g_recording = true;
  beep(1);  // сигнал о старте записи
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
  // Буфер стадии: 2 этапа по REC_BLOCK_BYTES (по одному на слот M5Unified).
  // В PSRAM — чисто стековыми не быть (ESP32 ~8 КБ стека).
  static PsramVector stage;
  try {
    if (stage.capacity() < REC_BLOCK_BYTES * 2) stage.resize(REC_BLOCK_BYTES * 2);
  } catch (const std::bad_alloc&) {
    M5.Mic.end(); M5.Speaker.begin(); g_recording = false;
    setResponse("Не хватает памяти для записи");
    return false;
  }
  // Контекст callback + сброс счётчиков (callback настраивается до первого record()).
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
  M5.update();  // фиксируем состояние кнопок до первого опроса
  while (!stop && (millis() - start) < MAX_RECORD_SECONDS * 1000UL) {
    // Кнопка A: edge (wasPressed) — второе нажатие завершит запись.
    // Первое нажатие (старт) уже поглощено в loop() до вызова записи.
    if (M5.BtnA.wasPressed()) stop = true;
    // Подача новых заявок: максимум 2 в перелёте (2 слота M5Unified),
    // пока в накопитель ещё есть место. Не выдаём заявку, если stop уже
    // получили — иначе в цикле, где кнопка нажата, но wasPressed() ещё не
    // сработал, уйдёт лишний блок в полёт (гонка, даёт +1 блок после стоп).
    uint8_t freeMask = g_recStageFree.load(std::memory_order_acquire);
    size_t ready = g_recReady.load(std::memory_order_acquire);
    if (!stop && freeMask != 0 && ready < maxBytes) {
      int half = (freeMask & 1) ? 0 : 1;
      uint8_t* dst = stage.data() + (size_t)half * REC_BLOCK_BYTES;
      size_t chunk = maxBytes - ready;
      if (chunk > REC_BLOCK_BYTES) chunk = REC_BLOCK_BYTES;
      // Клеймируем этап ЗАБИТЫМ ДО record(). Sebab: в M5Unified 0.3.1
      // record() публикует слот (slot.length.store + xTaskNotifyGive) под
      // _rec_lock и capture-задача может быть разбужена и выполнить callback
      // (micBufferRelease) В ТЕЧЕНИЕ record(), до его возвращения. Если
      // клеймить «занят» ПОСЛЕ record(), callback уже free-ом освобождает
      // этап, а fetch_and затем снова ставит «занят» — состояние свободного
      // буфера теряется, запись зависает. Клеймим до вызова.
      g_recStageFree.fetch_and((uint8_t)~(1 << half), std::memory_order_acq_rel);
      if (!M5.Mic.record(dst, chunk, SAMPLE_RATE, false)) {
        // record() вернул false — заявка НЕ опубликована, callback для этого
        // этапа НЕ будет вызван (заявки, сброшенные end()/при нет slot'а,
        // не callback'ут). Освобождаем этап вручную, чтобы он мог повториться.
        g_recStageFree.fetch_or((uint8_t)(1 << half), std::memory_order_acq_rel);
      }
      // true: этап остаётся занятым; callback освободит его после заполнения.
    }
    if (ready >= maxBytes) break;  // весь максимум записан — завершаем запись
    // Индикатор уровня: ТОЛЬКО завершённые данные (g_recReady).
    size_t rStart = (ready > REC_BLOCK_BYTES) ? ready - REC_BLOCK_BYTES : 0;
    int rms = (ready > rStart) ? computeRms(out.data() + rStart, ready - rStart) : 0;
    drawRecordingUI(millis() - start, rms);
    // Проверка застоя: есть выданные блоки, но они не освобождаются.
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
  // Дождёмся завершения всех выданных блоков (drain) с таймаутом.
  // Без этого end() бросит незавершённые заявки без callback — потеря данных.
  uint32_t wstart = millis();
  while (g_recStageFree.load(std::memory_order_acquire) != 0b11 &&
         (millis() - wstart) < REC_FINISH_TIMEOUT_MS) {
    M5.update(); delay(2);
  }
  bool drained = (g_recStageFree.load(std::memory_order_acquire) == 0b11);
  M5.Mic.end();
  M5.Mic.setBufferReleaseCallback(nullptr, nullptr);  // снимаем callback после end()
  M5.Speaker.begin();  // возвращаем буззер
  size_t finalBytes = g_recReady.load(std::memory_order_acquire);
  out.resize(finalBytes);
  g_recOut = nullptr;
  g_recStage = nullptr;
  g_recording = false;
  // Диагностика (главный цикл, не callback — без новых гонков):
  // причина остановки, число блоков, байты, состояние этапов.
  size_t fullBlocks = finalBytes / REC_BLOCK_BYTES;
  size_t partialBytes = finalBytes % REC_BLOCK_BYTES;
  Serial.printf("[rec] stop reason=%s fullBlocks=%u partial=%u bytes=%u stageFree=0x%X\n",
                stall ? "stall" : (drained ? "button/max" : "timeout"),
                (unsigned)fullBlocks, (unsigned)partialBytes, (unsigned)finalBytes,
                (unsigned)g_recStageFree.load(std::memory_order_acquire));
  if (stall) {
    setResponse("Микрофон не даёт данных (застой)");
    return false;
  }
  if (!drained) {
    setResponse("Запись не завершена (таймаут). Повторите");
    return false;
  }
  if (finalBytes < MIC_MIN_BYTES) {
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

// Проверка заголовка WAV: RIFF / WAVE / fmt  / data + согласие размеров
bool isValidWavHeader(const PsramVector& wav) {
  if (wav.size() < 44) return false;
  const uint8_t* w = wav.data();
  if (memcmp(w + 0, "RIFF", 4) != 0 || memcmp(w + 8, "WAVE", 4) != 0 ||
      memcmp(w + 12, "fmt ", 4) != 0 || memcmp(w + 36, "data", 4) != 0)
    return false;
  // Размер data-чанка в заголовке должен соответствовать фактическому PCM.
  uint32_t dlen = (uint32_t)w[40] | ((uint32_t)w[41] << 8) | ((uint32_t)w[42] << 16) | ((uint32_t)w[43] << 24);
  return (wav.size() - 44) == dlen;  // фактический PCM == заявленный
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

// Проверка конфигурации TLS: корневой сертификат задан и является PEM.
bool tlsConfigValid() {
  return TLS_CA_CERT.length() > 0 &&
         strstr(TLS_CA_CERT.c_str(), "-----BEGIN CERTIFICATE-----") != nullptr;
}

// Настройка TLS-клиента: применяет корневой сертификат. Валидация конфигурации
// (CA задан + PEM) делается в setup()/tlsConfigValid() — если она пройдена,
// запрос отправляется с проверкой сертификата. Если нет — API-вызовы блокируются
// по g_tlsError ДО отправки (а configureTLS возвращает false — abort перед POST).
// Никогда не отключать проверку (setInsecure). Ключи/пароли не выводятся.
// При невалидной конфигурации (CA отсутствует или не PEM) возвращает false —
// API-вызов должен НЕ формировать запрос (abort перед отправкой). Никогда не
// отключает проверку сертификата (setInsecure). Ключи/пароли не выводятся.
// g_tlsError здесь не меняет — это глобальный флаг конфигурации, который ставится
// в setup() и блокирует processUtterance на входе; его переписывание здесь
// сломало бы цикл повторов при 429/5xx/сетевых ошибках.
bool configureTLS(WiFiClientSecure& wcs, const char* service) {
  if (!tlsConfigValid()) {
    Serial.printf("[TLS] %s: ОШИБКА КОНФИГУРАЦИИ — TLS_CA_CERT отсутствует или некорректен.\n", service);
    return false;   // запрос НЕ отправляется
  }
  wcs.setCACert(TLS_CA_CERT.c_str());   // production: проверка сертификата
  return true;
}

// Распознавание речи: WAV -> multipart/form-data POST в Groq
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
  if (!configureTLS(wcs, service)) {   // CA невалидны — запрос не отправляем
    g_lastError = String(service) + ": ошибка TLS — настройте TLS_CA_CERT";
    g_lastHttpCode = -2;  // отлично от HTTP-кодов: локальная ошибка конфигурации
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

// Добавление сообщения в историю с ограничением HIST_MAX и размером сообщения
void pushHistory(const String& role, const String& content) {
  if (content.isEmpty()) return;
  // Ограничиваем размер сообщения для безопасности памяти ESP32
  String c = content;
  if (c.length() > HIST_MSG_MAX) c = c.substring(0, HIST_MSG_MAX);
  if (g_history.size() >= HIST_MAX) g_history.erase(g_history.begin());
  g_history.push_back({role, c});
}

// Политика повторов HTTP: повтор только для временных/сетевых ошибок.
bool shouldRetryHttp(int httpCode) {
  if (httpCode < 0) return true;            // ошибка сети/DNS
  if (httpCode == 429) return true;        // превышен лимит
  if (httpCode >= 500 && httpCode < 600) return true;  // временные ошибки сервера
  return false;                            // постоянные ошибки — без повтора
}

// Генерация ответа: text -> JSON POST в Zexkora (/chat/completions).
// Собирает систему + историю + текущий вопрос. reasoning_content игнорируется.
bool chatWithAI(const String& question, String& answer) {
  const char* service = "Zexkora";
  if (g_tlsError) {
    g_lastError = String(service) + ": ошибка TLS — настройте TLS_CA_CERT";
    return false;
  }
  String url = String(ZEXKORA_BASE_URL) + "/chat/completions";
  WiFiClientSecure wcs;
  if (!configureTLS(wcs, service)) {   // CA невалидны — запрос не отправляем
    g_lastError = String(service) + ": ошибка TLS — настройте TLS_CA_CERT";
    g_lastHttpCode = -2;  // отлично от HTTP-кодов: локальная ошибка конфигурации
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
  // Считаем примерный размер JSON: model + system + history + user + обвес.
  // И динамически выделяем буфер в PSRAM (не фиксированный 4096).
  size_t est = 128 + strlen(SYSTEM_PROMPT) + question.length();
  for (size_t i = 0; i < g_history.size(); i++) est += g_history[i].role.length() + g_history[i].content.length() + 64;
  size_t cap = est + 256;
  if (cap < 512) cap = 512;
  if (cap > JSON_BUF_MAX) cap = JSON_BUF_MAX;  // верхняя граница безопасности
  PsramVector body;
  try {
    body.resize(cap);
  } catch (const std::bad_alloc&) {
    http.end();
    g_lastError = String(service) + ": не хватает PSRAM для запроса";
    return false;
  }
  JsonDocument doc;  // буфер документа (7.x: динамический; overflowed() проверит переполнение)
  doc["model"] = CHAT_MODEL;
  JsonArray msgs = doc["messages"].to<JsonArray>();  // messages — массив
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
  // Проверяем, что документ не переполнился, ДО сериализации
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
  int code = http.POST(body.data(), n);  // реальная длина JSON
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

// Общая обработка фразы: STT -> генерация ответа (с ограниченным повтором).
// Воспроизведение: текущий вопрос добавляется в запрос chatWithAI ровно один
// раз (в качестве последнего user-сообщения), а в историю он попадает только
// после успеха — во избежание дублирования.
bool processUtterance(const PsramVector& pcm) {
  if (!WiFi.isConnected()) {  // сеть упала — одна попытка переподключиться
    if (!connectWiFi()) { setResponse("Нет сети Wi-Fi"); return false; }
  }
  setStatus("Распознаю...");
  String transcript;
  // Ограниченное количество попыток STT: повтор только для сетевых/429/5xx.
  // Постоянные ошибки (400/401/403/...) — остановка без повтора.
  for (int i = 0; i < 2; i++) {
    if (transcribeAudio(pcm, transcript)) break;
    if (i + 1 < 2 && shouldRetryHttp(g_lastHttpCode)) {
      delay(RETRY_DELAY_MS);
    } else {
      break;  // постоянная ошибка — повтор не нужен
    }
  }
  if (transcript.isEmpty()) { setResponse(g_lastError); return false; }
  Serial.printf("[STT]  Распознано: %s\n", transcript.c_str());
  setStatus("Думаю...");
  String answer;
  // Ограниченное количество попыток чата: повтор только для сетевых/429/5xx.
  for (int i = 0; i < 2; i++) {
    if (chatWithAI(transcript, answer)) break;
    if (i + 1 < 2 && shouldRetryHttp(g_lastHttpCode)) {
      delay(RETRY_DELAY_MS);
    } else {
      break;  // постоянная ошибка — повтор не нужен
    }
  }
  if (answer.isEmpty()) { setResponse(g_lastError); return false; }
  // Успех: добавляем вопрос и ответ в историю ровно по одному разу
  pushHistory("user", transcript);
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
  // Сон LOW-POWER (не deep sleep): выключаем панель и Wi-Fi, сохраняем
  // работу микрофона/динамики и возможность проснуться по кнопке.
  // Deep sleep не используется — пробуждение по кнопке может быть недоступно.
  Serial.println("[sleep] Экран и Wi-Fi отключены (low-power sleep)");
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
  syncDisplaySize();          // зафиксируем реальные размеры дисплея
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
  static bool btnBCleared = false;   // очистка выполнена за удержание (один раз)
  static bool btnAReleased = true;   // кнопка A отпущена (защита от повторного старта)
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
    // Кнопка A: старт записи. Требуем отпускание до нового старта
    // (избегаем мгновенного перезапуска при удержании кнопки).
    if (!btnAReleased && !M5.BtnA.isPressed()) btnAReleased = true;  // отпустили
    if (M5.BtnA.isPressed() && btnAReleased && !g_recording) {
      btnAReleased = false;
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
    // Кнопка B: прокрутка (короткое) + очистка истории (удержание, один раз)
    if (M5.BtnB.isPressed()) {
      if (!btnBHeld) { btnBHeld = true; btnBStart = millis(); g_lastActivity = millis(); }
      else if (millis() - btnBStart >= BTN_LONGPRESS_MS && !btnBCleared) {
        clearHistory();
        btnBCleared = true;  // очистка только один раз за удержание
      }
    } else {
      if (btnBHeld) {
        // отпустили: если не было удержания — прокрутка
        if (!btnBCleared && millis() - btnBStart < BTN_LONGPRESS_MS && !g_lines.empty()) {
          scrollResponse(2);
          g_lastActivity = millis();
        }
        btnBHeld = false; btnBStart = 0; btnBCleared = false;
      }
    }
    // Энергосбережение: отключение дисплея и Wi-Fi (не deep sleep)
    if (millis() - g_lastActivity > IDLE_SLEEP_MS) { enterSleep(); }
    break;
  }
  default:
    // ST_RECORDING / ST_SENDING управляются блокирующими вызовами
    break;
  }
}
