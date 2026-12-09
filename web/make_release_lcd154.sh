#!/bin/sh
# 2026-12-04: the Waveshare ESP32-S3-Touch-LCD-1.54 build into web/lcd154/ (its own manifest.json and firmware/,
# the update address of that board: <site>/lcd154). Usage after:
#   idf.py -B build-lcd154 -DTAMANEST_BOARD=lcd154 -DSDKCONFIG=sdkconfig.lcd154 build
set -e
cd "$(dirname "$0")/.."
VER=$(sed -n 's/^set(PROJECT_VER "\(.*\)").*/\1/p' CMakeLists.txt)
B=build-lcd154; W=web/lcd154
mkdir -p $W/firmware
cp $B/bootloader/bootloader.bin $W/firmware/bootloader.bin
cp $B/partition_table/partition-table.bin $W/firmware/partition-table.bin
cp $B/ota_data_initial.bin $W/firmware/ota_data_initial.bin
cp $B/tamanest_lcd154.bin $W/firmware/tamanest.bin
PY=python3
$PY -c "import cryptography" 2>/dev/null || PY="$HOME/.espressif/tools/python/v6.1/venv/bin/python"
$PY web/sign_update.py $W/firmware/tamanest.bin || { echo "NOT SIGNED - stopping"; exit 1; }
BUILD=$(date +%Y%m%d%H%M%S)
cat > $W/manifest.json <<JSON
{
  "name": "TamaNest (ESP32-S3-LCD-1.54)",
  "version": "$VER",
  "home_assistant_domain": "",
  "new_install_prompt_erase": true,
  "new_install_improv_wait_time": 0,
  "builds": [
    {
      "chipFamily": "ESP32-S3",
      "parts": [
        { "path": "firmware/bootloader.bin?b=$BUILD", "offset": 0 },
        { "path": "firmware/partition-table.bin?b=$BUILD", "offset": 32768 },
        { "path": "firmware/ota_data_initial.bin?b=$BUILD", "offset": 6356992 },
        { "path": "firmware/tamanest.bin?b=$BUILD", "offset": 65536 }
      ]
    }
  ]
}
JSON
# the LCD 1.54 install button's manifest link gets the same cache-busting build id
sed -i '' "s|manifest=\"lcd154/manifest.json?b=[0-9]*\"|manifest=\"lcd154/manifest.json?b=$BUILD\"|" web/index.html
echo "web/lcd154 updated to TamaNest $VER for the LCD 1.54 board (build $BUILD)"
