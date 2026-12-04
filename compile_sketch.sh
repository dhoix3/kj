#!/bin/bash
# ============================================================================
# compile_sketch.sh — РУЧНАЯ кросс-компиляция одного .ino в объектный файл.
#
# ВНИМАНИЕ: это НЕ полноценная сборка firmware. Скрипт компилирует только
# один .ino в объектный файл (.o) с помощью xtensa-esp32-elf-g++ и заголовков
# ESP-IDF / Arduino-ESP32 core / M5Unified / M5GFX / ArduinoJson. Это доказывает
# совместимость API и типов, НО не выполняет полную линковку, не создаёт
# firmware-образа и не проверяет ресурсы устройства. Для полноценной сборки
# используйте `arduino-cli compile --fqbn esp32:esp32:m5stack_stickc_plus2`.
#
# Зависимости (пути переопределяются через переменные окружения):
#   ESP32_TOOLCHAIN  — путь к xtensa-esp32-elf-g++ (бинарный релиз/сборка)
#   ESP_IDF_DIR      — корень ESP-IDF (с компонентами)
#   ARDUINO_CORE_DIR — корень Arduino-ESP32 core (3.3.x)
#   M5GFX_DIR        — корень M5GFX (src/)
#   M5UNIFIED_DIR    — корень M5Unified (src/)
#   ARDUINOJSON_DIR  — корень ArduinoJson (src/), обязательно 7.x
#   SDKCONFIG_H      — путь к sdkconfig.h (hand-made, с defines)
#
# Пример:
#   ESP32_TOOLCHAIN=/opt/esp32-gcc ESP_IDF_DIR=/opt/esp-idf \
#   ARDUINO_CORE_DIR=/opt/arduino-esp32 M5GFX_DIR=/opt/M5GFX/src \
#   M5UNIFIED_DIR=/opt/M5Unified/src ARDUINOJSON_DIR=/opt/ArduinoJson/src \
#   SDKCONFIG_H=/opt/sdkconfig.h ./compile_sketch.sh
# ============================================================================
set -u

# --- Определяем корень репозитория относительно самого скрипта ---
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR" && pwd)"

# --- Переменные окружения с значениями по умолчанию ---
INO="${INO:-$REPO_ROOT/M5StickC_Plus2_AI_Assistant_Zexkora.ino}"
OUT="${OUT:-/tmp/sketch_test.o}"

ESP32_TOOLCHAIN="${ESP32_TOOLCHAIN:-/tmp/okfly/esp32_crossTool_new-main}"
ESP_IDF_DIR="${ESP_IDF_DIR:-/tmp/esp-idf-5.5.2}"
ARDUINO_CORE_DIR="${ARDUINO_CORE_DIR:-/tmp/arduino-esp32-3.3.12}"
M5GFX_DIR="${M5GFX_DIR:-/tmp/m5gfx/M5GFX-0.3.1/src}"
M5UNIFIED_DIR="${M5UNIFIED_DIR:-/tmp/m5unified/M5Unified-0.3.1/src}"
ARDUINOJSON_DIR="${ARDUINOJSON_DIR:-/tmp/arduinojson7/src}"
SDKCONFIG_H="${SDKCONFIG_H:-/tmp/sdkconfig.h}"

# --- Утилита проверки зависимости ---
missing() {
  echo "ОШИБКА: отсутствует зависимость: $1" >&2
  echo "  Установите/укажите путь через переменную окружения (см. header скрипта)." >&2
  exit 1
}

echo "== Проверка зависимостей =="
[ -n "$ESP32_TOOLCHAIN" ] || missing "ESP32_TOOLCHAIN (путь к xtensa-esp32-elf-g++)"
[ -f "$ESP32_TOOLCHAIN/bin/xtensa-esp32-elf-g++" ] || missing "xtensa-esp32-elf-g++ в $ESP32_TOOLCHAIN/bin/"
[ -n "$ESP_IDF_DIR" ] || missing "ESP_IDF_DIR (корень ESP-IDF)"
[ -d "$ESP_IDF_DIR/components" ] || missing "компоненты ESP-IDF в $ESP_IDF_DIR/components"
[ -n "$ARDUINO_CORE_DIR" ] || missing "ARDUINO_CORE_DIR (корень Arduino-ESP32 core)"
[ -d "$ARDUINO_CORE_DIR/cores/esp32" ] || missing "Arduino-ESP32 core (cores/esp32) в $ARDUINO_CORE_DIR"
[ -n "$M5GFX_DIR" ] || missing "M5GFX_DIR (M5GFX src/)"
[ -d "$M5GFX_DIR" ] || missing "M5GFX в $M5GFX_DIR"
[ -n "$M5UNIFIED_DIR" ] || missing "M5UNIFIED_DIR (M5Unified src/)"
[ -d "$M5UNIFIED_DIR" ] || missing "M5Unified в $M5UNIFIED_DIR"
[ -n "$ARDUINOJSON_DIR" ] || missing "ARDUINOJSON_DIR (ArduinoJson src/, 7.x)"
[ -d "$ARDUINOJSON_DIR" ] || missing "ArduinoJson в $ARDUINOJSON_DIR"
[ -n "$SDKCONFIG_H" ] || missing "SDKCONFIG_H (sdkconfig.h)"
[ -f "$SDKCONFIG_H" ] || missing "sdkconfig.h в $SDKCONFIG_H"
[ -f "$INO" ] || missing "скетч .ino: $INO"

GCC="$ESP32_TOOLCHAIN/bin/xtensa-esp32-elf-g++"
IDF="$ESP_IDF_DIR"
CORE="$ARDUINO_CORE_DIR"
echo "  toolchain: $GCC"
echo "  ESP-IDF:   $IDF"
echo "  core:      $CORE"
echo "  M5GFX:     $M5GFX_DIR"
echo "  M5Unified: $M5UNIFIED_DIR"
echo "  ArduinoJson: $ARDUINOJSON_DIR"
echo "  sdkconfig: $SDKCONFIG_H"
echo

# --- Build include paths from ESP-IDF components (skip host-only: linux, cmock) ---
IDF_INCLUDES=""
for comp in "$IDF"/components/*/include; do
    case "$comp" in
        *linux*|*cmock*) continue;;
    esac
    IDF_INCLUDES="$IDF_INCLUDES -I$comp"
done
IDF_INCLUDES="$IDF_INCLUDES -I$IDF/components/esp_hw_support/include -I$IDF/components/esp_hw_support/port -I$IDF/components/heap/include -I$IDF/components/esp_common/include -I$IDF/components/esp_system/include -I$IDF/components/esp_event/include -I$IDF/components/freertos/FreeRTOS-Kernel/include -I$IDF/components/freertos/config/include -I$IDF/components/freertos/config/include/freertos -I$IDF/components/freertos/config/xtensa/include -I$IDF/components/freertos/config/xtensa/include/freertos -I$IDF/components/freertos/FreeRTOS-Kernel/portable/xtensa/include -I$IDF/components/freertos/FreeRTOS-Kernel/portable/xtensa/include/freertos -I$IDF/components/freertos/FreeRTOS-Kernel-SMP/include -I$IDF/components/freertos/include -I$IDF/components/soc/include -I$IDF/components/hal/include -I$IDF/components/nvs_flash/include -I$IDF/components/app_update/include -I$IDF/components/bootloader_support/include -I$IDF/components/fatfs/include -I$IDF/components/spiffs/include -I$IDF/components/bt/include -I$IDF/components/esp_hid/include -I$IDF/components/esp_psram/include -I$IDF/components/esp_netif/include -I$IDF/components/lwip/include -I$IDF/components/esp-tls/include -I$IDF/components/esp_wifi/include -I$IDF/components/esp_ringbuf/include -I$IDF/components/driver/include -I$IDF/components/esp_timer/include -I$IDF/components/json/include -I$IDF/components/mdns/include -I$IDF/components/ulp/include -I$IDF/components/efuse/include"

SDKCONFIG_DIR="$(dirname "$SDKCONFIG_H")"
INCLUDES="$IDF_INCLUDES -I$SDKCONFIG_DIR -I$IDF/components/newlib/platform_include -I$IDF/components/freertos/esp_additions/include -I$IDF/components/xtensa/include -I$IDF/components/xtensa/esp32/include -I$IDF/components/soc/esp32/include -I$IDF/components/soc/esp32/register -I$IDF/components/hal/esp32/include -I$IDF/components/esp_hw_support/esp32/include -I$IDF/components/esp_system/esp32/include -I$IDF/components/esp_event/esp32/include -I$IDF/components/esp_netif/esp32/include -I$IDF/components/esp_wifi/esp32/include -I$IDF/components/driver/esp32/include -I$IDF/components/esp_timer/esp32/include -I$IDF/components/efuse/esp32/include -I$IDF/components/ulp/esp32/include -I$IDF/components/esp_ringbuf/esp32/include -I$IDF/components/esp_psram/esp32/include -I$IDF/components/esp_hid/esp32/include -I$IDF/components/mdns/esp32/include -I$IDF/components/json/esp32/include -I$IDF/components/nvs_flash/esp32/include -I$IDF/components/app_update/esp32/include -I$IDF/components/bootloader_support/esp32/include -I$IDF/components/fatfs/esp32/include -I$IDF/components/spiffs/esp32/include -I$IDF/components/bt/esp32/include -I$IDF/components/lwip/esp32/include -I$IDF/components/esp-tls/esp32/include -I$IDF/components/esp_rom/esp32/include -I$IDF/components/esp_rom/esp32/include/esp32 -I$IDF/components/esp_driver_touch_sens/hw_ver1/include -I$IDF/components/esp_adc/esp32/include -I$IDF/components/esp_adc/include -I$IDF/components/lwip/lwip/src/include -I$IDF/components/lwip/port/include -I$IDF/components/lwip/port/esp32xx/include -I$IDF/components/lwip/port/freertos/include -I$IDF/components/mbedtls/mbedtls/include -I$IDF/components/mbedtls/mbedtls/tf-psa-crypto/include -I$IDF/components/mbedtls/mbedtls/tf-psa-crypto/drivers/builtin/include -I$CORE/cores/esp32 -I$CORE/variants/esp32 -I$CORE/variants/m5stack_stickc_plus2 -I$M5GFX_DIR -I$M5UNIFIED_DIR -I$ARDUINOJSON_DIR"

# Add all core library include paths
LIB_INCLUDES=""
for lib in "$CORE"/libraries/*/src; do
    LIB_INCLUDES="$LIB_INCLUDES -I$lib"
done
INCLUDES="$INCLUDES $LIB_INCLUDES"

DEFINES="-DBOARD_HAS_PSRAM -DARDUINO=3312 -DARDUINO_ESP32 -DESP32 -DESP_PLATFORM -DESP_ARDUINO_VERSION_MAJOR=3 -DESP_ARDUINO_VERSION_MINOR=3 -DESP_ARDUINO_VERSION_PATCH=12 -D__ESP32__ -DCONFIG_ARDUINO_VARIANT=\"m5stack_stickc_plus2\" -DARDUINO_ARCH_ESP32 -DCONFIG_IDF_TARGET_ESP32=1 -DCONFIG_IDF_TARGET=\"esp32\" -DCONFIG_FREERTOS_HZ=100 -DCONFIG_FREERTOS_NUMBER_OF_CORES=2 -DCONFIG_FREERTOS_MAX_TASK_NAME_LEN=16 -DCONFIG_FREERTOS_USE_TICKLESS_IDLE=0 -DCONFIG_FREERTOS_USE_TIMERS=1 -DCONFIG_FREERTOS_QUEUE_REGISTRY_SIZE=0 -DCONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=1 -DCONFIG_FREERTOS_THREAD_LOCAL_STORAGE_POINTERS=1 -DCONFIG_FREERTOS_USE_IDLE_HOOK=0 -DCONFIG_FREERTOS_USE_TICK_HOOK=0 -DCONFIG_FREERTOS_CHECK_STACKOVERFLOW_NONE=0 -DCONFIG_FREERTOS_CHECK_STACKOVERFLOW_PTRVAL=1 -DCONFIG_FREERTOS_WATCHPOINT_END_OF_STACK=0 -DCONFIG_FREERTOS_IDLE_TIME_BEFORE_SLEEP=5 -DCONFIG_FREERTOS_ENABLE_BACKWARD_COMPATIBILITY=1 -DCONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=0 -DCONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS=0 -DCONFIG_FREERTOS_TLSP_DELETION_CALLBACKS=0"

echo "== Ручная кросс-компиляция (object-файл, НЕ full firmware build) =="
"$GCC" -c -Os -std=gnu++17 -mlongcalls \
    $DEFINES $INCLUDES \
    -fno-builtin-memcpy -fno-builtin-memset -fno-builtin-bzero -fno-builtin-stpcpy -fno-builtin-strncpy \
    -Wno-frame-address \
    -x c++ "$INO" -o "$OUT" 2>&1
RC=$?
echo "EXIT_CODE=$RC"
echo "Объектный файл: $OUT"
exit $RC
