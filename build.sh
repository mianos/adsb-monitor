#!/usr/bin/env bash
# Build wrapper.
#   BOARD=s3    ./build.sh [flash|monitor|erase]  Freenove FNK0104S 4" (ESP32-S3, default)
#   BOARD=ws7b  ./build.sh [flash|monitor|erase]  Waveshare ESP32-S3 Touch 7B
#   BOARD=p4    ./build.sh [flash|monitor|erase]  Waveshare ESP32-P4 Touch 7B
#
# Each board keeps its own build directory and sdkconfig, so switching does not
# cost a set-target round trip. Override the ESP-IDF install with IDF_PATH=... and
# the serial node with PORT=...; both are guessed if unset.
set -e
set -o pipefail
# No ESP-IDF on the Mac: builds run on esp-builder (~/walocal/AGENTS.md).
# Prefer the release/6.0 tree there; an explicit IDF_PATH overrides.
if [ -z "${IDF_PATH:-}" ]; then
    for c in /home/esp/esp-idf-6.0 "$HOME/esp-idf" "$HOME/.espressif/v6.0.3/esp-idf"; do
        if [ -f "$c/export.sh" ]; then IDF_PATH=$c; break; fi
    done
fi
if [ -z "${IDF_PATH:-}" ] || [ ! -f "$IDF_PATH/export.sh" ]; then
    echo "build.sh: no ESP-IDF found; on the Mac run ~/walocal/esp.sh $(basename "$PWD")" >&2
    exit 1
fi
export IDF_PATH
. "$IDF_PATH/export.sh" >/dev/null 2>&1
cd "$(dirname "$0")"

BOARD=${BOARD:-s3}
case "$BOARD" in
    s3)   TARGET=esp32s3; BUILD_DIR=build;      CONF=sdkconfig;      DEFAULTS="sdkconfig.defaults;sdkconfig.s3.defaults" ;;
    ws7b) TARGET=esp32s3; BUILD_DIR=build-ws7b; CONF=sdkconfig.ws7b; DEFAULTS="sdkconfig.defaults;sdkconfig.s3.defaults;sdkconfig.ws7b.defaults" ;;
    p4)   TARGET=esp32p4; BUILD_DIR=build-p4;   CONF=sdkconfig.p4;   DEFAULTS="sdkconfig.defaults;sdkconfig.p4.defaults" ;;
    *)    echo "build.sh: BOARD must be s3, ws7b or p4" >&2; exit 1 ;;
esac
# On macOS use the /dev/cu.* node: opening /dev/tty.* can report EBUSY.
PORT=${PORT:-$(ls /dev/ttyACM* /dev/cu.usbmodem* 2>/dev/null | head -n 1 || true)}

ARGS=(-B "$BUILD_DIR" -D "SDKCONFIG=$CONF" -D "SDKCONFIG_DEFAULTS=$DEFAULTS")

# esp_hosted 1.4.x asks for IDF's `sdmmc` component, but the header its SDIO
# transport includes (driver/sdmmc_host.h) moved to esp_driver_sdmmc in IDF 6, so
# it does not compile until that require is added. managed_components/ is
# generated, so the fix is applied here rather than committed.
patch_hosted() {
    local cmake=managed_components/espressif__esp_hosted/CMakeLists.txt
    if [ -f "$cmake" ] && ! grep -q esp_driver_sdmmc "$cmake"; then
        sed -i 's/PRIV_REQUIRES soc esp_event esp_netif esp_timer driver esp_wifi bt esp_http_client/PRIV_REQUIRES soc esp_event esp_netif esp_timer driver esp_driver_sdmmc esp_wifi bt esp_http_client/' "$cmake"
        echo "build.sh: pointed esp_hosted at esp_driver_sdmmc for IDF 6"
    fi
}
patch_hosted

if [ ! -f "$CONF" ] || ! grep -q "CONFIG_IDF_TARGET=\"$TARGET\"" "$CONF" 2>/dev/null; then
    idf.py "${ARGS[@]}" set-target "$TARGET"
    patch_hosted
fi

# The 7" board has no SmartConfig, so its Wi-Fi credentials are compiled in
# (ADS-B monitor -> WiFi SSID). They are written into the generated sdkconfig,
# which is ignored, rather than into a defaults file that would be committed.
if [ "$BOARD" = p4 ] && [ -n "$WIFI_SSID" ]; then
    sed -i '/^CONFIG_ADSB_WIFI_SSID=/d;/^CONFIG_ADSB_WIFI_PASSWORD=/d' "$CONF"
    printf 'CONFIG_ADSB_WIFI_SSID="%s"\nCONFIG_ADSB_WIFI_PASSWORD="%s"\n' "$WIFI_SSID" "${WIFI_PASS:-}" >> "$CONF"
fi

idf.py "${ARGS[@]}" build 2>&1 | tee "/tmp/adsb_build_$BOARD.log" | tail -n 40

case "$1" in
    flash | monitor | erase)
        if [ -z "$PORT" ]; then
            echo "build.sh: no serial port found; set PORT=/dev/ttyACM0" >&2
            exit 1
        fi
        ;;
esac
case "$1" in
    flash) idf.py "${ARGS[@]}" -p "$PORT" flash ;;
    monitor) idf.py "${ARGS[@]}" -p "$PORT" flash monitor ;;
    erase) idf.py "${ARGS[@]}" -p "$PORT" erase-flash ;;
esac
