/* ============================================================================
 *  M5StickC Plus2 — голосовой AI-ассистент (два провайдера)
 *  STT:  WAV -> Groq    /audio/transcriptions (WHISPER_MODEL) -> текст
 *  Чат:  текст -> Zexkora /chat/completions (CHAT_MODEL)     -> ответ
 *  ESP32-PICO-V3-02 (2 МБ PSRAM), ST7789v2 135x240, микрофон SPM1423 (I2S),
 *  кнопки A/B, буззер. M5StickCPlus2 1.0.2 / M5Unified 0.3.1 (StickCP2),
 *  ArduinoJson 6.x/7.x, Arduino-ESP32 core 2.0.17+/3.x.
 *  HTTPClient: begin(client, url) + POST(payload, size); setBody()/getResponseCode()
 *  были только в 1.0.x. POST() возвращает HTTP-код: >0 — статус, <0 — ошибка.
 * ============================================================================ */
#include <M5StickCPlus2.h>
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

const char* SYSTEM_PROMPT =
    "You are a concise voice assistant. Answer briefly, 2-3 short sentences.";
// Параметры записи / сети / энергосбережения
constexpr uint32_t SAMPLE_RATE = 16000;                  // Гц — оптимально для Whisper
constexpr size_t   REC_BLOCK_BYTES = 1024;               // блок записи (512 образцов)
constexpr uint32_t MAX_RECORD_SECONDS = 10;              // макс. запись (10 с = 320 КБ PCM)
constexpr uint32_t HTTP_TIMEOUT_MS = 60000;              // таймаут HTTP-запроса
constexpr uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000;      // таймаут подключения Wi-Fi
constexpr uint32_t WIFI_RETRY_MS = 30000;                // пауза между авто-подключениями
constexpr uint32_t IDLE_SLEEP_MS = 60000;                // «сон» через 60 с бездействия
constexpr uint32_t MIC_MIN_BYTES = SAMPLE_RATE / 4;      // мин. запись (0.25 с)
// Разметка экрана (135 x 240, поворот 1)
constexpr int HEADER_Y = 0, STATUS_Y = 10, RESPONSE_Y = 24, LINE_HEIGHT = 13;
constexpr size_t CHARS_PER_LINE = 22;   // 135 / 6 ≈ 22 (шрифт 6x8)
static const char BOUNDARY[] = "----M5StickCPlus2Boundary";
// Состояния и глобальные переменные
enum AppState { ST_IDLE, ST_RECORDING, ST_SENDING, ST_SLEEP }; static AppState g_state = ST_IDLE;
static String g_status, g_response, g_lastError;
static std::vector<String> g_lines;  // ответ, разбитый на ряды
static size_t g_scroll = 0;          // сдвиг при прокрутке (в рядах)
static uint32_t g_lastActivity = 0;  // мгновение последнего действия
// Аллокатор, предпочитающий PSRAM: WAV и multipart-тело не должны
// плодиться во внутреннем HEAP ESP32 — иначе OOM.
struct PsramAllocator {
using value_type = uint8_t; PsramAllocator() = default; PsramAllocator(const PsramAllocator&) = default;
template <class U> struct rebind { using other = PsramAllocator; };
uint8_t* allocate(size_t n) {  // PSRAM (fallback — malloc)
uint8_t* p = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_8BIT); if (!p) p = (uint8_t*)malloc(n);
    if (!p) { throw std::bad_alloc(); } return p;
}
void deallocate(uint8_t* p, size_t) { free(p); }
}; using PsramVector = std::vector<uint8_t, PsramAllocator>;
// Подключение к Wi-Fi (с таймаутом)
bool connectWiFi() {
WiFi.mode(WIFI_STA); WiFi.disconnect(false); delay(100);
Serial.printf("[WiFi] Подключение к сети «%s»...\n", WIFI_SSID); WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
uint32_t start = millis();
while (millis() - start < WIFI_CONNECT_TIMEOUT_MS) {
if (WiFi.isConnected()) {
Serial.printf("[WiFi] Подключено. IP: %s\n", WiFi.localIP().toString().c_str()); return true;
}
delay(200);
}
Serial.println("[WiFi] Ошибка: не удалось подключиться"); return false;
}
// --- UI: заголовок и экран ---
void drawHeader() {
StickCP2.Display.setTextSize(1); StickCP2.Display.setTextColor(TFT_WHITE, TFT_BLACK);
StickCP2.Display.setCursor(0, HEADER_Y); StickCP2.Display.print("AI Assistant");
}
void drawScreen() {
StickCP2.Display.startWrite(); StickCP2.Display.fillScreen(TFT_BLACK); drawHeader();
if (!g_status.isEmpty()) {  // строка статуса
StickCP2.Display.setTextSize(1); StickCP2.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
StickCP2.Display.setCursor(0, STATUS_Y); StickCP2.Display.print(g_status.c_str());
}
// Ряды ответа (с прокруткой g_scroll)
StickCP2.Display.setTextColor(TFT_WHITE, TFT_BLACK);
const size_t linesPerScreen = (240 - RESPONSE_Y) / LINE_HEIGHT;
for (size_t i = g_scroll, n = 0; i < g_lines.size() && n < linesPerScreen; i++, n++) {
StickCP2.Display.setCursor(0, RESPONSE_Y + n * LINE_HEIGHT);  // позиция ряда
StickCP2.Display.print(g_lines[i].c_str());                   // сам ряд
}
StickCP2.Display.display();
}
void setStatus(const String& text) { g_status = text; drawScreen(); }
// Разбивает текст на ряды по maxChars символов (перенос по словам)
std::vector<String> wrapText(const String& text, size_t maxChars) {
std::vector<String> lines; String cur;
for (size_t i = 0; i < text.length(); i++) {
cur += text[i];
if (cur.length() >= maxChars) {
size_t space = cur.lastIndexOf(' ');
if (space > 0 && space + 1 < cur.length()) {
lines.push_back(cur.substring(0, space)); cur = cur.substring(space + 1);
} else {
lines.push_back(cur); cur = "";
}
}
}
if (!cur.isEmpty()) { lines.push_back(cur); } return lines;
}
void displayResponse() { drawScreen(); }
void setResponse(const String& text) {
g_response = text; g_lines = wrapText(text, CHARS_PER_LINE); g_scroll = 0; displayResponse();
}
// Прокрутка ответа на `lines` рядов вверх (кнопка B), без выхода за пределы
void scrollResponse(int lines) {
size_t linesPerScreen = (240 - RESPONSE_Y) / LINE_HEIGHT;
size_t maxScroll = (g_lines.size() > linesPerScreen) ? g_lines.size() - linesPerScreen : 0;
int next = (int)g_scroll + lines; if (next < 0) next = 0; if ((size_t)next > maxScroll) next = (int)maxScroll;
g_scroll = (size_t)next; drawScreen();
}
// RMS последнего блока — для индикатора уровня сигнала
int computeRms(const uint8_t* data, size_t len) {
size_t samples = len / 2; if (samples == 0) return 0; uint32_t sum = 0;
for (size_t i = 0; i < samples; i++) {
int16_t s = (int16_t)((data[2 * i] | ((uint16_t)data[2 * i + 1] << 8))); sum += (uint32_t)s * (uint32_t)s;
}
return (int)sqrt(sum / samples);
}
// Звуковые сигналы (буззер через M5.Speaker): times — сколько гудков
void beep(int times) {
for (int i = 0; i < times; i++) {
StickCP2.Speaker.tone(1000, 60);  // 1 кГц, 60 мс
delay(120);
}
}
// Экран записи: счётчик времени, индикатор уровня, анимация
void drawRecordingUI(uint32_t elapsedMs, int rms) {
StickCP2.Display.startWrite(); StickCP2.Display.fillScreen(TFT_BLACK); drawHeader();
StickCP2.Display.setTextSize(1); StickCP2.Display.setTextColor(TFT_YELLOW, TFT_BLACK);
StickCP2.Display.setCursor(0, STATUS_Y); StickCP2.Display.print("Recording ");
StickCP2.Display.printf("%02d:%02d", (int)(elapsedMs / 60000), (int)((elapsedMs / 1000) % 60));
int barW = (rms >= 3000) ? 110 : ((rms * 110) / 3000);  // индикатор уровня
StickCP2.Display.drawRect(0, 40, 110, 10, TFT_WHITE);
if (barW > 0) StickCP2.Display.fillRect(2, 42, barW, 6, TFT_GREEN);
if ((millis() / 400) % 2 == 0) StickCP2.Display.fillCircle(120, 20, 4, TFT_YELLOW);  // мигание
StickCP2.Display.display();
}
// Запись с микрофона (I2S, SPM1423). out — Raw PCM (16 бит, моно) на PSRAM.
// Асинхронная модель M5Unified 0.3.x: record() ставит блок в очередь
// capture-задачи (макс. 2 слота), при отпускании ждём isRecording()==0.
// Микрофон и буззер используют один аудиопорт (см. mic.ino) — не одновременно.
bool recordAudio(PsramVector& out) {
if (!StickCP2.Mic.isEnabled()) { setResponse("Микрофон недоступен"); return false; }
beep(1);  // сигнал о старте записи
StickCP2.Speaker.end();
if (!StickCP2.Mic.begin()) {
StickCP2.Speaker.begin(); setResponse("Не удалось запустить микрофон"); return false;
}
const size_t maxBytes = (size_t)SAMPLE_RATE * sizeof(int16_t) * MAX_RECORD_SECONDS;
try {
if (out.capacity() < maxBytes) out.resize(maxBytes);
} catch (const std::bad_alloc&) {
StickCP2.Mic.end(); StickCP2.Speaker.begin(); setResponse("Не хватает памяти для записи"); return false;
}
size_t filled = 0, blockStart = 0;  // записали / начало последнего блока
uint32_t start = millis();
while (StickCP2.BtnA.isPressed() && (millis() - start) < MAX_RECORD_SECONDS * 1000UL) {
while (filled < maxBytes && StickCP2.Mic.isRecording() < 2) {
size_t chunk = maxBytes - filled; if (chunk > REC_BLOCK_BYTES) chunk = REC_BLOCK_BYTES;
if (!StickCP2.Mic.record(out.data() + filled, chunk, SAMPLE_RATE, false))
break;  // слот занят — попробуем позже
filled += chunk; blockStart = filled - chunk;
}
drawRecordingUI(millis() - start, computeRms(out.data() + blockStart, filled - blockStart));
StickCP2.update(); delay(8);
}
while (StickCP2.Mic.isRecording() > 0) { StickCP2.update(); delay(2); }  // дождёмся блоков
StickCP2.Mic.end();
StickCP2.Speaker.begin();  // возвращаем буззер
out.resize(filled);
if (filled < MIC_MIN_BYTES) {
setResponse("Запись пуста — зажмите кнопку A дольше"); return false;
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
const uint32_t dataLen = (uint32_t)pcm.size(); wav.resize(44 + dataLen); uint8_t* w = wav.data();
memcpy(w + 0, "RIFF", 4); putLE32(w + 4, 36 + dataLen); memcpy(w + 8, "WAVE", 4); memcpy(w + 12, "fmt ", 4);
putLE32(w + 16, 16);           // размер структуры fmt
putLE16(w + 20, 1);            // PCM
putLE16(w + 22, 1);            // 1 канал (моно)
putLE32(w + 24, SAMPLE_RATE);  // частота
putLE32(w + 28, SAMPLE_RATE * 2);  // битрейт
putLE16(w + 32, 2);            // блок align
putLE16(w + 34, 16);           // бит на образец
memcpy(w + 36, "data", 4); putLE32(w + 40, dataLen); memcpy(w + 44, pcm.data(), dataLen);
}
// Проверка заголовка WAV: RIFF / WAVE / fmt  / data
bool isValidWavHeader(const PsramVector& wav) {
if (wav.size() < 44) { return false; } const uint8_t* w = wav.data();
return memcmp(w + 0, "RIFF", 4) == 0 && memcmp(w + 8, "WAVE", 4) == 0 &&
memcmp(w + 12, "fmt ", 4) == 0 && memcmp(w + 36, "data", 4) == 0;
}
// Собирает multipart/form-data тело (бинарное WAV + модель) в PSRAM
PsramVector buildMultipartBody(const PsramVector& wav, const char* model) {
PsramVector body; body.reserve(wav.size() + 512);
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
return String(service) + ": ошибка " + String(httpCode) + ": " + body.substring(0, 100);
}
// Распознавание речи: WAV -> multipart/form-data POST в Groq
// (/audio/transcriptions, OpenAI-совместимый эндпоинт). Проверка заголовка WAV.
bool transcribeAudio(const PsramVector& pcm, String& text) {
PsramVector wav; buildWav(pcm, wav);
if (!isValidWavHeader(wav)) {
g_lastError = "Ошибка: некорректный заголовок WAV"; return false;
}
const char* service = "Groq"; String url = String(GROQ_BASE_URL) + "/audio/transcriptions";
WiFiClientSecure wcs;
wcs.setInsecure();  // прототип: без проверки сертификата. В проде — setCACert(rootCA).
HTTPClient http;
if (!http.begin(wcs, url)) {
g_lastError = "Не удалось начать HTTP-запрос (STT)"; return false;
}
http.setTimeout(HTTP_TIMEOUT_MS); http.addHeader("Authorization", "Bearer " + String(GROQ_API_KEY));
// Бинарное multipart-тело в PSRAM. POST(payload, size) — не setBody
// (setBody удалён в HTTPClient 2.0.13+/3.x).
PsramVector body = buildMultipartBody(wav, WHISPER_MODEL); int code = http.POST(body.data(), body.size());
String resp = http.getString(); http.end();
if (code < 0) {
g_lastError = String(service) + " STT: ошибка сети: " + http.errorToString(code); return false;
}
if (code != 200) { g_lastError = apiErrorString(service, code, resp); return false; }
// Парсинг: {"text": "..."}
DynamicJsonDocument doc(2048);
if (deserializeJson(doc, resp)) {
g_lastError = String(service) + " STT: некорректный JSON-ответ"; return false;
}
const char* t = doc["text"];
if (!t || !*t) { g_lastError = String(service) + " STT: пустой ответ"; return false; }
text = t; return true;
}
// Генерация ответа: text -> JSON POST в Zexkora (/chat/completions).
// «messages» — массив, поэтому createNestedArray + add<JsonObject>().
bool chatWithAI(const String& question, String& answer) {
const char* service = "Zexkora"; String url = String(ZEXKORA_BASE_URL) + "/chat/completions";
WiFiClientSecure wcs;
wcs.setInsecure();  // TODO(prod): wcs.setCACert(rootCA) вместо setInsecure
HTTPClient http;
if (!http.begin(wcs, url)) {
g_lastError = "Не удалось начать HTTP-запрос (AI)"; return false;
}
http.setTimeout(HTTP_TIMEOUT_MS); http.addHeader("Authorization", "Bearer " + String(ZEXKORA_API_KEY));
http.addHeader("Content-Type", "application/json"); DynamicJsonDocument doc(4096); doc["model"] = CHAT_MODEL;
JsonArray msgs = doc.createNestedArray("messages");  // messages — массив
JsonObject m = msgs.add<JsonObject>(); m["role"] = "system"; m["content"] = SYSTEM_PROMPT;
JsonObject m2 = msgs.add<JsonObject>(); m2["role"] = "user"; m2["content"] = question.c_str(); char buf[4096];
size_t n = serializeJson(doc, buf, sizeof(buf));
if (n == 0) {
http.end(); g_lastError = String(service) + ": текст запроса слишком длинный"; return false;
}
int code = http.POST(String(buf)); String resp = http.getString(); http.end();
if (code < 0) {
g_lastError = String(service) + ": ошибка сети: " + http.errorToString(code); return false;
}
if (code != 200) { g_lastError = apiErrorString(service, code, resp); return false; }
// Парсинг: choices[0].message.content. reasoning_content (если шлюз
// его отдаёт) намеренно игнорируется — читаем только content.
DynamicJsonDocument rdoc(8192);
if (deserializeJson(rdoc, resp)) {
g_lastError = String(service) + ": некорректный JSON-ответ"; return false;
}
const char* c = rdoc["choices"][0]["message"]["content"];
if (!c || !*c) { g_lastError = String(service) + ": пустой ответ"; return false; }
answer = c; return true;
}
// Общая обработка фразы: STT -> генерация ответа
bool processUtterance(const PsramVector& pcm) {
if (!WiFi.isConnected()) {  // сеть упала — одна попытка переподключиться
if (!connectWiFi()) { setResponse("Нет сети Wi-Fi"); return false; }
}
setStatus("Transcribing..."); String transcript;
if (!transcribeAudio(pcm, transcript)) { setResponse(g_lastError); return false; }
Serial.printf("[STT]  Распознано: %s\n", transcript.c_str()); setStatus("Thinking..."); String answer;
if (!chatWithAI(transcript, answer)) { setResponse(g_lastError); return false; }
setStatus("Ready"); setResponse(answer); return true;
}
// --- Энергосбережение: «сон» и пробуждение ---
void enterSleep() {
Serial.println("[sleep] Экран и Wi-Fi отключены (сон)");
StickCP2.Display.setBrightness(0);  // выключаем панель
WiFi.disconnect(true);              // снимаем с сети
g_state = ST_SLEEP;
}
void wakeUp() {
Serial.println("[wake] Пробуждение по кнопке"); StickCP2.Display.setBrightness(255);
if (!WiFi.isConnected()) { connectWiFi(); } setStatus("Ready"); g_state = ST_IDLE; g_lastActivity = millis();
}
// В сне слушаем кнопки: любое нажатие — пробуждение
void sleepLoop() {
StickCP2.update();
if (StickCP2.BtnA.wasPressed() || StickCP2.BtnB.wasPressed() ||
StickCP2.BtnA.isPressed() || StickCP2.BtnB.isPressed()) {
wakeUp();
}
}
void setup() {
Serial.begin(115200); Serial.println();
Serial.println("[init] M5StickC Plus2 — AI-ассистент (Zexkora Gateway)");
auto cfg = M5.config();  // стандартная конфигурация M5Unified
StickCP2.begin(cfg);     // дисплей, кнопки, буззер
StickCP2.Display.setRotation(1);  // 135 x 240
StickCP2.Display.setBrightness(255);
// NOTE: в M5Unified 0.3.1 M5.Lcd существует (M5GFX& Lcd = Display), но
// используем StickCP2.Display — то же устройство, без неоднозначности.
StickCP2.Display.setTextWrap(true); StickCP2.Display.setTextSize(1);
StickCP2.Speaker.setVolume(255);  // громкость буззера
// Настройка микрофона: 16 кГц — оптимально для Whisper
auto mcfg = StickCP2.Mic.config(); mcfg.sample_rate = SAMPLE_RATE; StickCP2.Mic.config(mcfg);
g_lastActivity = millis(); setStatus("WiFi...");
if (connectWiFi()) {
setStatus("Ready");
} else {
setStatus("No WiFi"); setResponse("Не удалось подключиться к Wi-Fi\nПроверьте SSID и пароль");
}
}
void loop() {
StickCP2.update();  // обновление кнопок и динамики буззера
switch (g_state) {
case ST_SLEEP:
sleepLoop(); break;
case ST_IDLE: {
// Авто-переподключение при потере сети (раз в 30 с, не пингуем постоянно)
static uint32_t lastWifiTry = 0;
if (!WiFi.isConnected() && millis() - lastWifiTry > WIFI_RETRY_MS) {
lastWifiTry = millis(); if (connectWiFi()) setStatus("Ready");
}
// Удержание кнопки A — запись и обработка фразы
if (StickCP2.BtnA.isPressed()) {
g_lastActivity = millis(); g_state = ST_RECORDING;
PsramVector audio;  // буфер записи на PSRAM
if (recordAudio(audio)) {
g_state = ST_SENDING;
if (processUtterance(audio)) beep(2);  // успех — два гудка
else beep(3);                         // ошибка — три гудка
} else {
beep(3);
}
g_state = ST_IDLE; g_lastActivity = millis();
}
// Кнопка B — прокрутка ответа вверх
if (!g_lines.empty() && StickCP2.BtnB.wasPressed()) {
scrollResponse(2); g_lastActivity = millis();
}
// Энергосбережение: сон после длительного бездействия
if (millis() - g_lastActivity > IDLE_SLEEP_MS) { enterSleep(); } break;
}
default:
// ST_RECORDING / ST_SENDING управляются блокирующими вызовами
break;
}
}