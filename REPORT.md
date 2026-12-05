# DHOIX STUDY — технический отчёт (7-й класс, M5StickC Plus2)

**Репозиторий:** `dhoix3/kj`
**Файл:** `M5StickC_Plus2_AI_Assistant_Zexkora.ino`
**Бранч:** `arena/722f5fde-kj`
**Дата:** 2026-12-05

## 0. DHOIX STUDY — трансформация голосового ассистента в карманного помощника

### 0.1 Цель

Перевод существующей прошивки голосового AI-ассистента (Zexkora + Groq STT)
в **DHOIX STUDY** — карманный помощник для 7-го класса. Развитие существующего
проекта, не переписывание с нуля. Ввод AI — **только текст с экранной
клавиатуры**; микрофон для ввода AI не используется.

### 0.2 Что реализовано

| Объект | Статус |
|---|---|
| Главное меню (6 пунктов) | ✅ Шпаргалки / DeepSeek AI / Калькулятор / Тесты / История / Настройки |
| 3-кнопочное управление | ✅ A=следующий, B=предыдущий, C=подтверждение; debounce, edge |
| A/B через прямой GPIO | ✅ GPIO37/GPIO39 (M5Unified для Plus2 не отображает A/B) |
| C через BtnPWR | ✅ GPIO35, короткое нажатие; питание сохранено |
| Экранная клавиатура | ✅ RU/EN/цифры; UTF-8; backspace, clear, слой, отправка, назад |
| Кириллический шрифт | ✅ Кастомный 5×7 bitmap (PROGMEM, Flash-only), 171 glyph |
| Шпаргалки (офлайн) | ✅ 6 предметов, 8+ тем; поиск без интернета |
| DeepSeek AI (текст) | ✅ через существующий `chatWithAI()`; 6 режимов; русский prompt |
| `processTextQuestion()` | ✅ неблокирующий (отдельный поток); история после успеха |
| Калькулятор | ✅ +−×÷, скобки, процент, отрицательные, десятичные |
| Тесты (офлайн) | ✅ 4 предмета; вопрос/варианты/проверка/объяснение/счёт |
| История диалога | ✅ ограниченная, просмотр, прокрутка, очистка |
| Сохранённые функции | ✅ `chatWithAI`, `drawScreen`, `setResponse`, `scrollResponse`, `pushHistory`, `recordAudio`, `transcribeAudio`, `processUtterance` |

### 0.3 Файлы, созданные/изменённые

**Новые файлы:**
- `dhoix_font.h` — генерированный 5×7 Cyrillic bitmap шрифт (PROGMEM)
- `dhoix_font_render.h` — рендерер шрифта (M5GFX.drawPixel)
- `dhoix_cheatsheets.h` — офлайн шпаргалки (6 предметов, Flash-данные)
- `dhoix_calculator.h` — парсер/вычислитель выражений
- `dhoix_tests.h` — офлайн тесты (4 предмета)
- `dhoix_keyboard.h` — экранная клавиатура (RU/EN/цифры, UTF-8)
- `dhoix_buttons.h` — управление кнопками A/B/C (debounce, GPIO)
- `secrets.example.h` — шаблон конфигурации
- `secrets.h` — локальная конфигурация (НЕ в Git)
- `.gitignore` — исключение `secrets.h`
- `tools/gen_font.py` — генератор шрифта

**Изменённый файл:**
- `M5StickC_Plus2_AI_Assistant_Zexkora.ino` — трансформация в DHOIX STUDY
  (добавлено меню, клавиатура, `processTextQuestion()`, экраны шпаргалок/
  калькулятора/тестов/истории/настроек; все существующие функции сохранены)

**Изменённые тестовые файлы:**
- `tests/test_main.cpp` — +117 новых CHECKs (DHOIX STUDY)
- `tests/run_tests.sh` — добавлен `-I"$REPO_ROOT"` для dhoix-модулей
- `tests/stubs/Arduino.h` — добавлены GPIO (`digitalRead`, `pinMode`, `g_fakeGpio`),
  `toLowerCase()`/`toUpperCase()`
- `tests/stubs/M5GFX.h` — добавлен `drawPixel()`
- `tests/stubs/M5Unified.h` — добавлен `BtnPWR`

### 0.4 Ключевые технические решения

**Кнопки A/B (Plus2):** M5Unified 0.3.1 для `board_M5StickCPlus2` настраивает
только `BtnPWR` (gpio35, bit 4). `BtnA` (gpio37)/`BtnB` (gpio39) не отображаются
через API кнопок. DHOIX STUDY читает A/B напрямую через `digitalRead(GPIO37/39)`.
C — через `M5.BtnPWR`.

**Кириллица:** M5GFX 0.3.1 содержит только японские шрифты — нет кириллических
glyph. Решение: кастомный 5×7 моноширинный bitmap шрифт в PROGMEM (Flash-only,
без PSRAM). Генератор `tools/gen_font.py` покрывает ASCII + А-Я/а-я/ё/Ё +
цифры + математические символы. Рендерер декодирует UTF-8 и рисует пиксели
через `M5GFX.drawPixel`.

**Неблокирующий AI:** `chatWithAI()` синхронный (HTTP+JSON, таймаут 60с).
`processTextQuestion()` запускает запрос в отдельном `std::thread`. Главный
цикл проверяет `g_aiReq.done` и вызывает `checkAiDone()` — рисует результат
только в основном потоке (фон не рисует). Параллельных запросов нет
(`g_aiReq.inProgress` защищает).

**Текстовый маршрут:** `processTextQuestion()` не вызывает `transcribeAudio()`,
не запускает микрофон, не вызывает `processUtterance()`. История добавляется
**только после успеха** (`checkAiDone()` при успешном ответе).

### 0.5 Тесты

```
bash tests/run_tests.sh
```

**Результат: 448 CHECKs, pass=448 fail=0, EXIT=0.**

- 331 оригинальный тест (UTF-8, TLS, повторы, UI, запись микрофона, WAV,
  гонка callback, computeCharsPerLine) — **сохранён без изменений**.
- 117 новых DHOIX STUDY: шрифт (25), шпаргалки (12), калькулятор (25),
  клавиатура (15), тесты (10), текстовый маршрут (6), навигация меню (12).

Стабильно на протяжении 5 последовательных запусков.

### 0.6 Аудит PR #9 (2026-12-05)

Финальный аудит выявил и исправил 3 реальных дефекта, влияющих на
сборку/работу устройства:

| Дефект | Пункт | Исправление |
|---|---|---|
| GPIO37/39 без `pinMode(INPUT_PULLUP)` — пины висят, чтение A/B нестабильно | 1 | Добавлен `pinMode(..., INPUT_PULLUP)` в `setup()` |
| Прямой доступ к PROGMEM-данным шрифта (`DHOIX_FONT_INDEX[code]`, `glyph[row]`) — некорректен на ESP32 (Harvard) | 5 | `pgm_read_word` / `pgm_read_byte` в `dhoix_font.h` / `dhoix_font_render.h`; stub-поддержка |
| `g_aiReq.done` / `.inProgress` — data race между worker-thread и main loop | 8 | `std::atomic<bool>` в `AiRequestState` |

Остальные 9 пунктов аудита (кнопки C/питание, debounce, совместимость,
UTF-8, неблокирующий AI, утечки, secrets, Zexkora Gateway, отсутствие
Groq Whisper в текстовом маршруте) — без дефектов.

Тесты после фиксов: 448 CHECKs, pass=448 fail=0 (ожидания не менялись).

### 0.6 Сборка для платы

**Стандартная FQBN-сборка (`arduino-cli compile`) НЕ выполнялась в данной
среде** — `arduino-cli` не установлен (PEP 668, отсутствие root, отсутствует
Go, release-ассеты заблокированы). Скрипт `compile_sketch.sh` делает
кросс-компиляцию объектного файла (`-c`), что доказывает корректность API,
типов и синтаксиса, но **не является полной сборкой прошивки**.

**Что остаётся проверить на аппаратном обеспечении:**
- Реальное отображение кириллицы на ST7789v2 135×240.
- Работа 3 кнопок (A/B через GPIO, C через BtnPWR) на реальном оборудовании.
- Скрин-клавиатура: навигация, ввод, смена слоя.
- DeepSeek AI: подключение к Zexkora Gateway, receive ответа.
- Калькулятор и тесты на экране.
- Энергосбережение (сон/пробуждение по кнопке).

---

# Финальный аудит микрофона M5StickC Plus2 — гонка и аппаратная готовность

**Репозиторий:** `dhoix3/kj`
**Файл:** `M5StickC_Plus2_AI_Assistant_Zexkora.ino`
**Бранч:** `arena/compilation-fixes-kj`
**Дата:** 2026-12-04

## 1. Вывод о гонке

**Гонка ВОЗМОЖНА и подтверждена реальным исходным кодом M5Unified 0.3.1.**
Было обнаружено и исправлено критическое состояние.

### Описание гонки (в исходном коде до фикса)

Порядок операций в `recordAudio()` был:

```cpp
if (M5.Mic.record(dst, chunk, SAMPLE_RATE, false)) {
  g_recStageFree.fetch_and((uint8_t)~(1 << half), std::memory_order_acq_rel);  // ❌ после
}
```

**Уязвимое window:** между вызовом `record()` и `fetch_and`.

## 2. Доказательство на основании исходного кода M5Unified 0.3.1

Из источников M5Unified 0.3.1 (`Mic_Class.inl`):

1. **Публикация слота (`_rec_try_locked`)**: `record()` публикует слот через
   `slot.length.store(array_len, release)` и **будит capture-задачу через
   `xTaskNotifyGive(_task_handle)` — всё под `_rec_lock`, ДО возвращения `record()`**.

2. **Capture-задача (`mic_task`)** consume-ет слот через атомарные
   `length.load(acquire)` — **БЕЗ взятия `_rec_lock`**. Она блокируется в
   `ulTaskNotifyTake(pdTRUE, portMAX_DELAY)` и разбуждается `xTaskNotifyGive`.

3. **Callback** вызывается в `release_current()` после заполнения буфера:
   `length.store(0, release)` → `_cb_buffer_release(args, data, total)`.

4. **Комментарий в `_rec_raw`** (прямое подтверждение): *"the publisher notifies
   while still holding it, so the callback often arrives before the unlock"*.

### Причина, почему это реальная гонка (не теоретическая)

- На dual-core ESP32 capture-задача (ядро 0/1) и главный поток (ядро 0/1)
  планируются параллельно.
- `xTaskNotifyGive` разбудивает capture-задачу **внутри `record()`**, до
  возвращения `record()` в главный поток.
- Capture-задача может consume-ить слот, заполнить буфер и вызвать callback
  (`micBufferRelease` → `fetch_or`) **до того, как главный поток вернётся из
  `record()` и выполнит `fetch_and`**.
- Результат: callback уже `fetch_or`-ом освобождает этап (бит установлен),
  а `fetch_and` затем стирает бит → этап остаётся «занятым» даже после
  освобождения → состояние свободного буфера теряется → запись зависает.

### Доказательство на тестах

Сtub `M5Unified.h` получил режим `syncCallback_`, моделирующий worst-case:
`record()` вызывает callback синхронно до возврата (как реальный M5Unified).

**С фиксом:** 331/331 PASS.
- **Без фикса (временный откат к старому порядку):** 5 тестов падают, включая
  все race-тесты (`race: >=5 blocks`, `race-2`, `race-3`, `race-4`) и
  `max recording pattern ok` — что подтверждает, что тесты реально ловят гонку.

## 3. Исправленные участки кода (аудиторские замечания)

### `micBufferRelease` — явная проверка адресов + безопасная обработка `length==0`

**Замечание 1 (последний ревью):** раньше `half = (data == stage0) ? 0 : 1` —
неизвестный указатель по умолчанию определялся как half 1 и освобождал случайный этап.
**Исправлено:** явная проверка обоих допустимых адресов:

```cpp
const uint8_t* stage0 = g_recStage->data();
const uint8_t* stage1 = g_recStage->data() + REC_BLOCK_BYTES;
int half = -1;
if ((const uint8_t*)data == stage0) half = 0;
else if ((const uint8_t*)data == stage1) half = 1;
if (half < 0) return;   // неизвестный указатель — игнорируем, этап не трогать
```

Если `data` не совпадает ни с одним — этап НЕ освобождается (не портится
состояние свободного буфера другого слота). Тест 6.8.4 проверяет: неизвестный
указатель (stageFree не трогаем), stage0 (half 0 освобождается), stage1 (half 1
освобождается).

**Замечание 4 (прошлый ревью):** `length==0` — этап освобождается без копирования
(не остаётся занятым навсегда). Контракт M5Unified: `record(array_len==0)` →
`false`, callback не вызывается; защитный путь length==0 всё равно освобождает этап.

Раньше: `if (!g_recOut || !g_recStage || length == 0) return;` — ранний return
до освобождения этапа. Если callback пришёл с `length==0` (защитный путь), этап
оставался занятым навсегда → зависение записи.

**Контракт M5Unified 0.3.1:** `record()` с `array_len==0` возвращает `false` и
callback **не вызывается** (ничего не ставится в очередь). Поэтому `length==0`
в callback — только защитная граница. При этом этап всё равно должен быть
освобождён, чтобы не остаться занятым.

**Исправление:** этап освобождается в обоих путях (и при копировании, и при
`length==0`/обнулённом накопителе), копирование происходит только если
`g_recOut` валиден и `length>0`.

### `recordAudio()` — клеймим этап ДО `record()`

```cpp
uint8_t freeMask = g_recStageFree.load(std::memory_order_acquire);
size_t ready = g_recReady.load(std::memory_order_acquire);
if (freeMask != 0 && ready < maxBytes) {
  int half = (freeMask & 1) ? 0 : 1;
  uint8_t* dst = stage.data() + (size_t)half * REC_BLOCK_BYTES;
  size_t chunk = maxBytes - ready;
  if (chunk > REC_BLOCK_BYTES) chunk = REC_BLOCK_BYTES;
  // Клеймируем этап ЗАБИТЫМ ДО record()...
  g_recStageFree.fetch_and((uint8_t)~(1 << half), std::memory_order_acq_rel);
  if (!M5.Mic.record(dst, chunk, SAMPLE_RATE, false)) {
    // record() вернул false — callback НЕ будет вызван: освобождаем вручную.
    g_recStageFree.fetch_or((uint8_t)(1 << half), std::memory_order_acq_rel);
  }
  // true: этап остаётся занятым; callback освободит его после заполнения.
}
```

**Почему это корректно:**
- Этап клеймится занятым ДО `record()`. Если callback сработает в течение
  `record()` (race), он `fetch_or`-ом освобождает этап — и бит уже не будет
  стёрт (нет последующего `fetch_and`). Состояние свободного буфера
  сохраняется.
- Если `record()` вернул `false` — заявка не опубликована, callback не вызван
  (заявки, сброшенные `end()`/при полном queue, не callback'ут). Освобождаем
  этап вручную → он может повториться.
- Это архитектурное исправление (изменение порядка операций), не «увеличение
  таймаута».

### Подсчёт блоков (замечание 5)

`finalBytes / REC_BLOCK_BYTES` — целочисленное деление, не учитывает частичный
последний блок. Исправлено: `fullBlocks = finalBytes / REC_BLOCK_BYTES`,
`partialBytes = finalBytes % REC_BLOCK_BYTES` — оба значения в диагностике.

### Диагностика (главный цикл, не callback — без новых гонков)

```cpp
Serial.printf("[rec] stop reason=%s blocks=%u bytes=%u stageFree=0x%X\n",
              stall ? "stall" : (drained ? "button/max" : "timeout"), ...);
```
```cpp
Serial.printf("[wav] size=%u dataLen=%u header=%s\n", ...);
```

### Фиксы компиляции (2026-12-04, отдельный PR)

**Фикс 1 — проверка PSRAM через `esp_ptr_external_ram()`:**
`psramOk()` раньше использовал `heap_caps_check_capability()`. Заменено на
`esp_ptr_external_ram(probe)` — совместимый API ESP-IDF/Arduino-ESP32 3.x
(`bool esp_ptr_external_ram(const void*)`, декларируется в
`esp_hw_support/include/esp_memory_utils.h`; заголовок `esp_ptr.h` **не существует**).
Добавлен `#include <esp_memory_utils.h>`. Проверка остаётся корректной:
выделяем 32 Б `MALLOC_CAP_SPIRAM`, проверяем принадлежность указателя внешней RAM,
освобождаем.

**Фикс 2 — `computeCharsPerLine()` через `textWidth()`:**
`M5.Display.getTextWidth()` не существует в M5GFX 0.3.1. Заменено на
`M5.Display.textWidth("MMMMMMMMMM")` (M5GFX 0.3.1, `LGFXBase.hpp`).

**Фикс 3 — ArduinoJson 7.x (депрекации устранены):**
Скетч использует API 7.x (`msgs.add<JsonObject>()`, `JsonDocument`).
Depрекации устранены безопасно: `DynamicJsonDocument`→`JsonDocument`,
`createNestedArray("messages")`→`doc["messages"].to<JsonArray>()`.
Pin-версия: **ArduinoJson 7.x** (6.x несовместим — нет `add<T>()` без аргумента).

**Фикс 4 — гонка при остановке (лишний блок в полёте):**
`recordAudio()` выдавал заявку в том же цикле, где кнопка уже нажата, но
`wasPressed()` ещё не сработал — уходил лишний блок после стоп. Добавлен
условие `!stop` к выдаче заявок: после получения команды остановки новые
заявки не выдаются. Не влияет на drain выданных блоков.

## 4. Безопасность callback (пункт 2)

`micBufferRelease` проверен:
- **Не выделяет память** — только `memcpy` + atomic.
- **Не выполняет сетевые запросы** — нет HTTP/WiFi.
- **Не блокирует capture-задачу** — нет lock/delay.
- **Данные копируются до повторного использования** — callback копирует в
  `g_recOut`, после чего исходный буфер освобождается (`fetch_or`) и может
  быть повторно использован только после этого.
- **Указатель `data` корректно сопоставляется** — `data == g_recStage->data()`
  → half 0, иначе half 1.
- **Размер блока проверяется** — `length == 0` → этап освобождается без
  копирования (не остаётся занятым навсегда).
- **Защита от переполнения** — `ready >= g_recMax || ready + length > g_recMax`
  → блок игнорируется, этап всё равно освобождается.
- **Жизненный цикл `g_recOut`/`g_recStage`:**
  - Callback настраивается до первого `record()`, снимается **после**
    `M5.Mic.end()` возвращает (`setBufferReleaseCallback(nullptr, nullptr)`).
  - `g_recOut`/`g_recStage` обнуляются **после** снятия callback — нет
    возможности обращения к освобождённым объектам.

## 5. Результаты тестов

**Среда:** g++ -std=gnu++17 с 10 stub-библиотеками (+ `esp_memory_utils.h`) + `syncCallback_`-режим гонки.

**Итог: 331/331 PASS (exit 0), стабильно на 80+ прогонов из чистого клона.**

### Новые тесты (6.7 — гонка callback, 6.8 — граничные случаи)

| Тест | Проверка |
|---|---|
| `race: >=5 blocks` | callback в течение record(), ≥5 блоков |
| `race: pattern byte-correct` | реальные байты, порядок, без потерь/дубля |
| `race-2: >=6 blocks` | два быстрых callback подряд |
| `race-2: pattern correct` | rapid callbacks — корректность |
| `race-3: >=20 blocks` | многократное повторное использование обоих этапов |
| `race-3: pattern correct` | stage reuse — отсутствие коррупции |
| `race-4: >=8 blocks captured on stop` | остановка во время заполнения |
| `race-4: pattern correct` | stop during fill — без потери/дубля |
| `race-5: last block drained` | drain последнего блока |
| `race-5: drained pattern correct` | drained data корректны |
| `race-6: no dup from mixed mode` | смешанный режим — отсутствие дублирования |
| `race-6: pattern correct` | mixed mode — корректность |

**6.8 — граничные случаи (аудиторские замечания):**

| Тест | Проверка |
|---|---|
| `len0: stage freed after recording` | callback `length==0` — этап освобождён, не зависает |
| `len0: size consistent` | размер согласован |
| `partial: exact 320000 bytes` | запись до максимума |
| `partial: 312 full blocks` | 312 полных блока |
| `partial: last block is 512 bytes` | частичный блок = 512 Б |
| `partial: pattern correct` | pattern полных + частичного блока |
| `partial: no loss/dup` | без потерь/дублирования |
| `drain: g_recOut nulled` | `end()` гарантирует завершение callback до обнуления |
| `drain: g_recStage nulled` | `end()` гарантирует завершение callback до обнуления |
| `drain: stageFree=0b11` | все этапы свободны после `end()` |
| `drain: g_recording reset` | флаг сброшен |
| `unknown-ptr: stageFree unchanged` | неизвестный указатель — этап не освобождён |
| `unknown-ptr: no data copied` | данные не скопированы |
| `stage0: half 0 freed` | stage0 корректно освобождает half 0 |
| `stage1: half 1 freed` | stage1 корректно освобождает half 1 |

Все существующие тесты сохранены (итого 331). Ожидаемые значения не менялись.

## 6. Реальная ESP32-сборка

**В песочнице СБОРКА НЕВОЗМОЖНА** — причина:

- `arduino-cli` не установлен; пакет с таким именем отсутствует на PyPI.
- Бинарный релиз arduino-cli redirected с `github.com` на
  `objects.githubusercontent.com` (redirect target подтверждён), который
  **не входит** в список разрешённых хостов.
- `curl` на релиз-ассет завершается с exit 35 (SSL/редирект на недоступный
  хост).
- `pip download arduino-cli` → «No matching distribution found».

**Проведено вместо этого (ручная кросс-компиляция):**
- (a) **Ручная кросс-компиляция `.ino`** (`compile_sketch.sh`):
  xtensa-esp32-elf-g++ **8.2.0** + заголовки ESP-IDF **5.5.2** +
  M5Unified/M5GFX **0.3.1** + ArduinoJson **7.x** + ручной `sdkconfig.h`.
  Результат: **EXIT_CODE=0, 0 errors, 0 warnings** (депрекации ArduinoJson
  устранены: `DynamicJsonDocument`→`JsonDocument`,
  `createNestedArray`→`doc[key].to<JsonArray>()`). Object-файл (`.o`)
  создан (~213 КБ; путь к нему задаётся переменной `OUT` в скрипте). **Это
  доказывает совместимость API/типов и корректность синтаксиса, НО НЕ
  является стандартной сборкой firmware** и не подменяет
  `arduino-cli compile` для FQBN. Не выполняет линковку полного firmware,
  не проверяет ресурсы устройства, не является выпуском прошивки.
- (b) Проверка API против реально скачанных источников M5Unified 0.3.1,
  M5GFX 0.3.1, ArduinoJson 7.x.
- (c) Хост-тесты 331/331.
- (d) **Стандартная ESP32-сборка требует устройства/сертификата** — выполнить
  вручную по инструкции в `README.md` (Windows 11, Arduino CLI,
  `esp32:esp32:m5stack_stickc_plus2`).

**Инструкция для Windows 11** (сокращённо, подробности в README.md):
```powershell
arduino-cli core update-index
arduino-cli core install esp32:esp32
# M5Unified 0.3.1 → libraries/M5Unified/
arduino-cli lib install ArduinoJson
arduino-cli compile --fqbn esp32:esp32:m5stack_stickc_plus2 M5StickC_Plus2_AI_Assistant_Zexkora.ino
arduino-cli upload -p COM5 --fqbn esp32:esp32:m5stack_stickc_plus2 M5StickC_Plus2_AI_Assistant_Zexkora.ino
```

## 7. Аппаратная проверка

Полная пошаговая инструкция: **`HARDWARE_VERIFICATION.md`**. Включает:
1. Запуск устройства.
2. Проверка инициализации микрофона.
3. Запись короткого аудиофрагмента.
4. Повторная запись.
5. Проверка остановки кнопкой.
6. Проверка WAV.
7. Проверка передачи аудио в STT.
8. Проверка повторных записей без перезагрузки.

Диагностические сообщения: `[rec] stop reason=... blocks=N bytes=M stageFree=0xX`,
`[wav] header=ok|BAD`, `[STT] Распознано: ...`.

## 8. Тесты в репозитории

Тесты и stub-файлы перенесены в `tests/` для независимого воспроизведения:

- `tests/test_main.cpp` — хост-тестный харнесс (331 CHECK).
- `tests/stubs/*.h` — 10 stub-заголовков (Arduino, M5Unified, M5GFX, WiFi,
  HTTPClient, ArduinoJson, ESP32 heap, esp_memory_utils).
- `tests/run_tests.sh` — одна документированная команда запуска.
- `tests/test_output_sample.txt` — пример полного вывода.

**Запуск из чистого клона:**
```bash
git clone <repo> && cd <repo>
bash tests/run_tests.sh
```

**Стоб не подменяет реальный контракт M5Unified:** stub `M5Unified.h` моделирует
фактический контракт 0.3.1 (2 слота, callback с тем же `data`/`length`, `end()`
без callback для dropped requests). Режим `syncCallback_` явно документирован как
модель documented worst-case гонки (callback в течение record()), описанного в
исходном коде M5Unified 0.3.1.

## 9. Ограничения

- Реальная ESP32-сборка и upload не выполнены в песочнице (см. п. 6).
- Хост-тесты используют stub-библиотеки — проверяют логику, не драйверы.
- `TLS_CA_CERT` должен быть заполнен пользователем.
- Аппаратная проверка на M5StickC Plus2 не выполнена в песочнице — требуется
  физическое устройство (см. `HARDWARE_VERIFICATION.md`).
- **Проект не объявляется полностью готовым без аппаратной проверки.**

## 10. Заключение

Гонка в микрофоне **подтверждена и исправлена архитектурно** (клеймим этап до
`record()`). Callback безопасен. Тесты 331/331 PASS, включая тесты,
специально моделирующих гонку (callback в течение record()). Реальная
ESP32-сборка невозможна в песочнице — инструкция для Windows 11 готова.
Аппаратная проверка — по `HARDWARE_VERIFICATION.md`.

## Изменённые файлы

- `M5StickC_Plus2_AI_Assistant_Zexkora.ino` — фикс гонки + диагностика +
  фиксы компиляции (`esp_ptr_external_ram`, `textWidth`, ArduinoJson 7.x,
  фикс гонки остановки).
- `README.md` — инструкция сборки для Windows 11 + статус сборки/тестов.
- `REPORT.md` — этот отчёт.
- `HARDWARE_VERIFICATION.md` — инструкция аппаратной проверки.
- `tests/test_main.cpp` — хост-тестный харнесс (331 CHECK), включая тесты
  6.7 (гонка) и 6.8 (граничные случаи); stub `esp_ptr_external_ram`.
- `tests/stubs/M5Unified.h` — stub с режимом `syncCallback_` для моделирования гонки.
- `tests/stubs/esp_memory_utils.h` — stub `esp_ptr_external_ram()`.
- `tests/stubs/ArduinoJson.h` — stub 7.x API (`JsonDocument`, `to<JsonArray>()`).
- `tests/stubs/M5GFX.h` — stub `textWidth()`.
- `compile_sketch.sh` — ручная кросс-компиляция (ручная проверка API/типов).
- `tests/run_tests.sh` — команда запуска.
- `tests/test_output_sample.txt` — пример вывода.
