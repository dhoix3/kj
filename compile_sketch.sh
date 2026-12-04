#!/bin/bash
set -e
INO="/home/user/kj/M5StickC_Plus2_AI_Assistant_Zexkora.ino"
OUT="/tmp/sketch_test.o"

GCC=/tmp/okfly/esp32_crossTool_new-main/bin/xtensa-esp32-elf-g++
IDF=/tmp/esp-idf-5.5.2
CORE=/tmp/arduino-esp32-3.3.12
M5GFX=/tmp/m5gfx/M5GFX-0.3.1/src
M5UNI=/tmp/m5unified/M5Unified-0.3.1/src
AJ=/tmp/arduinojson7/src

# Build include paths from ESP-IDF components (skip host-only: linux, cmock)
IDF_INCLUDES=""
for comp in "$IDF"/components/*/include; do
    case "$comp" in
        *linux*|*cmock*) continue;;
    esac
    IDF_INCLUDES="$IDF_INCLUDES -I$comp"
done
IDF_INCLUDES="$IDF_INCLUDES -I$IDF/components/esp_hw_support/include -I$IDF/components/esp_hw_support/port -I$IDF/components/heap/include -I$IDF/components/esp_common/include -I$IDF/components/esp_system/include -I$IDF/components/esp_event/include -I$IDF/components/freertos/FreeRTOS-Kernel/include -I$IDF/components/freertos/config/include -I$IDF/components/freertos/config/include/freertos -I$IDF/components/freertos/config/xtensa/include -I$IDF/components/freertos/config/xtensa/include/freertos -I$IDF/components/freertos/FreeRTOS-Kernel/portable/xtensa/include -I$IDF/components/freertos/FreeRTOS-Kernel/portable/xtensa/include/freertos -I$IDF/components/freertos/FreeRTOS-Kernel-SMP/include -I$IDF/components/freertos/include -I$IDF/components/soc/include -I$IDF/components/hal/include -I$IDF/components/nvs_flash/include -I$IDF/components/app_update/include -I$IDF/components/bootloader_support/include -I$IDF/components/fatfs/include -I$IDF/components/spiffs/include -I$IDF/components/bt/include -I$IDF/components/esp_hid/include -I$IDF/components/esp_psram/include -I$IDF/components/esp_netif/include -I$IDF/components/lwip/include -I$IDF/components/esp-tls/include -I$IDF/components/esp_wifi/include -I$IDF/components/esp_ringbuf/include -I$IDF/components/driver/include -I$IDF/components/esp_timer/include -I$IDF/components/json/include -I$IDF/components/mdns/include -I$IDF/components/ulp/include -I$IDF/components/efuse/include"

INCLUDES="$IDF_INCLUDES -I/tmp -I$IDF/components/newlib/platform_include -I$IDF/components/freertos/esp_additions/include -I$IDF/components/xtensa/include -I$IDF/components/xtensa/esp32/include -I$IDF/components/soc/esp32/include -I$IDF/components/soc/esp32/register -I$IDF/components/hal/esp32/include -I$IDF/components/esp_hw_support/esp32/include -I$IDF/components/esp_system/esp32/include -I$IDF/components/esp_event/esp32/include -I$IDF/components/esp_netif/esp32/include -I$IDF/components/esp_wifi/esp32/include -I$IDF/components/driver/esp32/include -I$IDF/components/esp_timer/esp32/include -I$IDF/components/efuse/esp32/include -I$IDF/components/ulp/esp32/include -I$IDF/components/esp_ringbuf/esp32/include -I$IDF/components/esp_psram/esp32/include -I$IDF/components/esp_hid/esp32/include -I$IDF/components/mdns/esp32/include -I$IDF/components/json/esp32/include -I$IDF/components/nvs_flash/esp32/include -I$IDF/components/app_update/esp32/include -I$IDF/components/bootloader_support/esp32/include -I$IDF/components/fatfs/esp32/include -I$IDF/components/spiffs/esp32/include -I$IDF/components/bt/esp32/include -I$IDF/components/lwip/esp32/include -I$IDF/components/esp-tls/esp32/include -I$IDF/components/esp_rom/esp32/include -I$IDF/components/esp_rom/esp32/include/esp32 -I$IDF/components/esp_driver_touch_sens/hw_ver1/include -I$IDF/components/esp_adc/esp32/include -I$IDF/components/esp_adc/include -I$IDF/components/lwip/lwip/src/include -I$IDF/components/lwip/port/include -I$IDF/components/lwip/port/esp32xx/include -I$IDF/components/lwip/port/freertos/include -I$IDF/components/mbedtls/mbedtls/include -I$IDF/components/mbedtls/mbedtls/tf-psa-crypto/include -I$IDF/components/mbedtls/mbedtls/tf-psa-crypto/drivers/builtin/include -I$CORE/cores/esp32 -I$CORE/variants/esp32 -I$CORE/variants/m5stack_stickc_plus2 -I$M5GFX -I$M5UNI -I$AJ"

# Add all core library include paths
LIB_INCLUDES=""
for lib in "$CORE"/libraries/*/src; do
    LIB_INCLUDES="$LIB_INCLUDES -I$lib"
done
INCLUDES="$INCLUDES $LIB_INCLUDES"

DEFINES="-DBOARD_HAS_PSRAM -DARDUINO=3312 -DARDUINO_ESP32 -DESP32 -DESP_PLATFORM -DESP_ARDUINO_VERSION_MAJOR=3 -DESP_ARDUINO_VERSION_MINOR=3 -DESP_ARDUINO_VERSION_PATCH=12 -D__ESP32__ -DCONFIG_ARDUINO_VARIANT=\"m5stack_stickc_plus2\" -DARDUINO_ARCH_ESP32 -DCONFIG_IDF_TARGET_ESP32=1 -DCONFIG_IDF_TARGET=\"esp32\" -DCONFIG_FREERTOS_HZ=100 -DCONFIG_FREERTOS_NUMBER_OF_CORES=2 -DCONFIG_FREERTOS_MAX_TASK_NAME_LEN=16 -DCONFIG_FREERTOS_USE_TICKLESS_IDLE=0 -DCONFIG_FREERTOS_USE_TIMERS=1 -DCONFIG_FREERTOS_QUEUE_REGISTRY_SIZE=0 -DCONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=1 -DCONFIG_FREERTOS_THREAD_LOCAL_STORAGE_POINTERS=1 -DCONFIG_FREERTOS_USE_IDLE_HOOK=0 -DCONFIG_FREERTOS_USE_TICK_HOOK=0 -DCONFIG_FREERTOS_CHECK_STACKOVERFLOW_NONE=0 -DCONFIG_FREERTOS_CHECK_STACKOVERFLOW_PTRVAL=1 -DCONFIG_FREERTOS_WATCHPOINT_END_OF_STACK=0 -DCONFIG_FREERTOS_IDLE_TIME_BEFORE_SLEEP=5 -DCONFIG_FREERTOS_ENABLE_BACKWARD_COMPATIBILITY=1 -DCONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=0 -DCONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS=0 -DCONFIG_FREERTOS_TLSP_DELETION_CALLBACKS=0"

# Try compiling to object file
"$GCC" -c -Os -std=gnu++17 -mlongcalls \
    $DEFINES $INCLUDES \
    -fno-builtin-memcpy -fno-builtin-memset -fno-builtin-bzero -fno-builtin-stpcpy -fno-builtin-strncpy \
    -Wno-frame-address \
    -x c++ "$INO" -o "$OUT" 2>&1
echo "EXIT_CODE=$?"
