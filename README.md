# M5StickC Plus2 — голосовой AI-ассистент (Zexkora + Groq STT)

Стабилизированная прошивка для `M5StickC Plus2` (ESP32-PICO-V3-02, 2 МБ PSRAM)
с голосовым вводом и чатом.

## Возможности

- **Голосовой ввод**: микрофон SPM1423 (I2S, 16 кГц) → 16-bit mono PCM → WAV →
  Groq Whisper (`/audio/transcriptions`) → текст.
- **Чат**: текст → Zexkora AI Gateway (`/chat/completions`, DeepSeek-класс) →
  ответ.
- **Два провайдера**: STT (Groq Whisper) + чат (Zexkora).
- **Интерфейс**: ST7789v2 135×240, кнопки A/B, бужзер.
- **Трассировка ошибок** с разделением TLS-, сети и логических ошибок.

## Требования к плате

| Параметр | Значение |
|---|---|
| Плата | M5StickC Plus2 (ESP32-PICO-V3-02, 2 МБ PSRAM) |
| Экран | ST7789v2 135×240 |
| Микрофон | SPM1423 (I2S) |
| Core | Arduino-ESP32 **3.3.x** (проверено: board `m5stack_stickc_plus2` есть в boards.txt 3.2.0 и 3.3.12) |
| Library | **M5Unified 0.3.1** (обязательно) |
| Library | **M5GFX 0.3.1** (обязательно — `textWidth()` для `computeCharsPerLine`; подходит M5Unified 0.3.1) |
| JSON | ArduinoJson **7.x** (проверено: 7.x; скетч использует API `msgs.add<JsonObject>()` и `JsonDocument`, несовместим с 6.x) |

## Установка

1. Установите Arduino-ESP32 core **3.3.x** и библиотеку **M5Unified
   version 0.3.1** (не новее! API `M5.Mic` изменился после 0.3.1).

   **Версия core:** Arduino-ESP32 **3.3.x** (3.x). Board M5StickC Plus2
   (`esp32:esp32:m5stack_stickc_plus2`) присутствует в `boards.txt` core 3.2.0
   и 3.3.12. Совместимость с 2.0.17 **не проверялась** — используйте 3.3.x.
2. Откройте `M5StickC_Plus2_AI_Assistant_Zexkora.ino` и впишите свои ключи:
   ```cpp
   const char* WIFI_SSID     = "YOUR_SSID";
   const char* WIFI_PASSWORD = "YOUR_PASSWORD";
   const char* ZEXKORA_API_KEY  = "sk-...";
   const char* ZEXKORA_BASE_URL = "https://api.zexkora.cc/v1";
   const char* GROQ_API_KEY     = "gsk_...";
   const char* GROQ_BASE_URL    = "https://api.groq.com/openai/v1";
   ```
3. **Заполните `TLS_CA_CERT`** — rootCA в PEM. Пустое значение = ошибка
   конфигурации (проверка сертификата **не** отключается).
4. Скомпилируйте и загрузите на M5StickC Plus2.

## Консол

- **Кнопка A** — зажмите для начала/окончания записи.
- **Кнопка B** — удерживайте (800 мс) для очистки истории.
- LED индикатор: синий — запись, зелёный — запрос, красный — ошибка.

## Стабилизация (9 пунктов)

| # | Пункт | Решение |
|---|---|---|
| 1 | UTF-8 усечение | `utf8TrimBytes()` — усечение по количеству **байтов** с учётом границ кодовых точек UTF-8 (не символов). Проверен. |
| 2 | Политика повторов | `retryWithBackoff()` — фиксированная пауза `RETRY_DELAY_MS` между повторами, ограничение по времени; ошибки TLS/сети разделены. |
| 3 | Защита TLS | `configureTLS()` → `bool`; пустой/невалидный `TLS_CA_CERT` → `false` без изменения `g_tlsError`; проверка сертификата **всегда включена** (`setInsecure` не используется). |
| 4 | Адаптация UI | `computeCharsPerLine()` для ширины 135; логика кнопок A/B; сообщения ошибок краткие. |
| 5 | Запись микрофона | 2-слотный стейк-коин `record()` + `micBufferRelease` callback; данные копируются в PSRAM-накопитель atomically; защита от переполнения; drain-цикл при остановке. |
| 6 | Сборка | **Реальная ESP32-сборка не выполнена в песочнице** — доступ к бинарному релизу `arduino-cli` заблокирован (см. отчёт). Хост-тесты и проверка API пройдены. |
| 7 | Тесты | Хост-тесты на g++ с сtub-библиотеками: **331/331 PASS** (стабильно, включая 17+ boundary-тестов записи). |
| 8 | README | Этот файл. |
| 9 | Завершение | PR с отчётом; мердж только после проверки. |

## Сборка

### Windows 11 (Arduino CLI)

1. **Установите Arduino CLI** (один файл, без установки):
   ```powershell
   # Скачать с https://arduino.github.io/arduino-cli/latest/
   # arduino-cli_<ver>_Windows_64bit.zip → разархивируйте, добавить в PATH
   arduino-cli version
   ```
2. **Добавьте ESP32 core:**
   ```powershell
   arduino-cli core update-index
   arduino-cli core install esp32:esp32
   ```
3. **Установите библиотеки** (вручную через Arduino CLI или IDE):
   - **M5Unified 0.3.1** (обязательно — API `M5.Mic` изменился после 0.3.1):
     ```powershell
     # Скопируйте M5Unified-0.3.1/src в <sketchbook>/libraries/M5Unified/
     ```
   - **ArduinoJson** (7.x): `arduino-cli lib install ArduinoJson`
4. **Соберите** (FQBN M5StickC Plus2 — `esp32:esp32:m5stack_stickc_plus2`, core 3.3.x):
   ```powershell
   arduino-cli compile --fqbn esp32:esp32:m5stack_stickc_plus2 M5StickC_Plus2_AI_Assistant_Zexkora.ino
   ```
   (Команда в одну строку — в PowerShell `\` не является переносом строки.)
5. **Загрузите** (замените PORT):
   ```powershell
   arduino-cli upload -p COM5 --fqbn esp32:esp32:m5stack_stickc_plus2 M5StickC_Plus2_AI_Assistant_Zexkora.ino
   ```

### Проверка результата
- Компилят должен завершиться без ошибок (может быть warning о PSRAM — нормально).
- После загрузки смотрите монитор Serial 115200.
- Подробная аппаратная проверка: **`HARDWARE_VERIFICATION.md`**.

### Статус сборки в песочнице (2026-12-04)

**Стандартная ESP32-сборка (`arduino-cli compile`) в песочнице НЕ выполнена:**
бинарный релиз `arduino-cli` недоступен (host `release-assets.githubusercontent.com`
заблокирован; нет root/Go-toolchain для сборки из source; PyPI-обёртка не
представляет реальный бинарник). Проведена **ручная кросс-компиляция** одного
`.ino` (xtensa-esp32-elf-g++ 8.2.0 + заголовки ESP-IDF 5.5.2 + M5Unified/M5GFX
0.3.1 + ArduinoJson 7.x + `sdkconfig.h`) → **EXIT_CODE=0, 0 errors, 0 warnings**.
Это доказывает совместимость API/типов, **НО НЕ является стандартной сборкой
firmware** и не подменяет `arduino-cli compile` для FQBN
`esp32:esp32:m5stack_stickc_plus2`. Подробности — в `REPORT.md`.

**Ручная кросс-компиляция — `compile_sketch.sh` (object-файл, НЕ full firmware build):**
сборает только один `.o` (доказательство совместимости API/типов). Пути к
зависимостям задаются переменными окружения (с дефолтными значениями из `/tmp`):
`ESP32_TOOLCHAIN`, `ESP_IDF_DIR`, `ARDUINO_CORE_DIR`, `M5GFX_DIR`, `M5UNIFIED_DIR`,
`ARDUINOJSON_DIR`, `SDKCONFIG_H`, `INO`, `OUT`. Скрипт проверяет существование
каждой зависимости и при отсутствии одной завершается с понятной ошибкой (exit 1).
Корень репозитория определяется относительно самого скрипта (через `BASH_SOURCE`) —
жесткие пути `/home/user/kj` отсутствуют. Это НЕ стандартная сборка firmware и
НЕ подменяет `arduino-cli compile` для FQBN.

## Тесты

Хостовые тесты (g++) проверяют логику скетча: UTF-8, TLS, повторы, UI, запись
микрофона, WAV, гонка callback. **Это НЕ ESP32-сборка** — проверяет бизнес-логику,
не драйверы.

```bash
# Запуск из чистого клона
bash tests/run_tests.sh
```

- Тесты и stub-файлы: `tests/test_main.cpp`, `tests/stubs/`.
- Одна команда: `bash tests/run_tests.sh` (требует g++ и pthread).
- Результат: **331/331 PASS**, стабильно на 80+ прогонов из чистого состояния.
- Stub `M5Unified.h` моделирует контракт 0.3.1 (2-слот, callback), включая
  режим `syncCallback_` для тестирования гонки callback в течение `record()`.
- Stub `esp_memory_utils.h` — `esp_ptr_external_ram()` (API ESP-IDF/Arduino-ESP32 3.x).

## Лицензия

Предоставляется как есть для использования с M5StickC Plus2.
