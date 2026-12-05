#!/usr/bin/env bash
# Запуск хост-тестов для M5StickC_Plus2_AI_Assistant_Zexkora.ino
#
# Хост-тесты проверяют логику скетча (UTF-8, TLS, повторы, UI, запись микрофона,
# WAV, гонка callback) на g++ с stub-библиотеками. Это НЕ ESP32-сборка — она
# проверяет бизнес-логику, не драйверы.
#
# Зависимости: g++ (gcc ≥ 7), pthread.
#
# Команда:
#   bash tests/run_tests.sh
#
# Результат:二进制 /tmp/m5stickc_tests, вывод в stdout. exit 0 = все тесты прошли.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SKETCH="$REPO_ROOT/M5StickC_Plus2_AI_Assistant_Zexkora.ino"
TEST="$REPO_ROOT/tests/test_main.cpp"
STUBS="$REPO_ROOT/tests/stubs"
OUT="${1:-/tmp/m5stickc_tests}"

if ! command -v g++ >/dev/null 2>&1; then
  echo "ОШИБКА: g++ не найден. Установите gcc/g++ (например: apt install g++)." >&2
  exit 1
fi

echo "=== Сборка хост-тестов ==="
echo "sketch:  $SKETCH"
echo "test:    $TEST"
echo "stubs:   $STUBS"

g++ -std=gnu++17 -Wall -Wextra -I"$STUBS" -I"$REPO_ROOT" -x c++ "$SKETCH" "$TEST" -o "$OUT" -pthread

echo ""
echo "=== Запуск тестов ==="
"$OUT"
RC=$?
echo ""
if [ $RC -eq 0 ]; then
  echo "=== ALL TESTS PASSED ==="
else
  echo "=== TESTS FAILED (exit $RC) ===" >&2
fi
exit $RC
