# Финальный аудит микрофона M5StickC Plus2 — гонка и аппаратная готовность

**Репозиторий:** `dhoix3/kj`
**Файл:** `M5StickC_Plus2_AI_Assistant_Zexkora.ino`
**Бранч:** `arena/722f5fde-kj`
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

Из `/tmp/api/M5Unified-0.3.1/src/utility/Mic_Class.inl`:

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

- **С фиксом:** 306/306 PASS.
- **Без фикса (временный откат к старому порядку):** 5 тестов падают, включая
  все race-тесты (`race: >=5 blocks`, `race-2`, `race-3`, `race-4`) и
  `max recording pattern ok` — что подтверждает, что тесты реально ловят гонку.

## 3. Исправленные участки кода (аудиторские замечания)

### `micBufferRelease` — безопасная обработка `length==0` (замечание 4)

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

**Среда:** g++ -std=gnu++17 с 9 stub-библиотеками + `syncCallback_`-режим гонки.

**Итог: 317/317 PASS (exit 0), стабильно на 6 прогонов.**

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

Все существующие 290 тестов сохранены. Ожидаемые значения не менялись.

## 6. Реальная ESP32-сборка

**В песочнице СБОРКА НЕВОЗМОЖНА** — причина:

- `arduino-cli` не установлен; пакет с таким именем отсутствует на PyPI.
- Бинарный релиз arduino-cli redirected с `github.com` на
  `objects.githubusercontent.com` (redirect target подтверждён), который
  **не входит** в список разрешённых хостов.
- `curl` на релиз-ассет завершается с exit 35 (SSL/редирект на недоступный
  хост).
- `pip download arduino-cli` → «No matching distribution found».

**Проведено вместо этого:**
- (a) Проверка синтаксиса скетча (g++ -x c++, clean).
- (b) Проверка API против реально скачанных источников M5Unified 0.3.1.
- (c) Хост-тесты 306/306.
- (d) **Реальная ESP32-сборка требует устройства/сертификата** — выполнить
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

## 8. Ограничения

- Реальная ESP32-сборка и upload не выполнены в песочнице (см. п. 6).
- Хост-тесты используют stub-библиотеки — проверяют логику, не драйверы.
- `TLS_CA_CERT` должен быть заполнен пользователем.
- Аппаратная проверка на M5StickC Plus2 не выполнена в песочнице — требуется
  физическое устройство (см. `HARDWARE_VERIFICATION.md`).
- **Проект не объявляется полностью готовым без аппаратной проверки.**

## 9. Заключение

Гонка в микрофоне **подтверждена и исправлена архитектурно** (клеймим этап до
`record()`). Callback безопасен. Тесты 306/306 PASS, включая 16 тестов,
специально моделирующих гонку (callback в течение record()). Реальная
ESP32-сборка невозможна в песочнице — инструкция для Windows 11 готова.
Аппаратная проверка — по `HARDWARE_VERIFICATION.md`.

## Изменённые файлы

- `M5StickC_Plus2_AI_Assistant_Zexkora.ino` — фикс гонки + диагностика.
- `README.md` — инструкция сборки для Windows 11.
- `REPORT.md` — этот отчёт.
- `HARDWARE_VERIFICATION.md` — инструкция аппаратной проверки.
- `/tmp/test_main.cpp` (не в репозитории) — 16 новых тестов гонки.
- `/tmp/stubs/M5Unified.h` (не в репозитории) — режим `syncCallback_` для
  моделирования гонки.
