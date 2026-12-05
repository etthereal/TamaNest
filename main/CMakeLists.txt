idf_component_register(
    SRCS "main.c" "rtc_pcf85063.c" "battery_axp2101.c" "wifi_update.c" "file_server.c" "font_p2_woff2.c" "dlc.c" "t18_bench.c" "t18_game.c" "t18_ble.c" "battery_lcd154.c"
    INCLUDE_DIRS "."
    REQUIRES tama_core t18_core fatfs esp_timer esp_partition nvs_flash esp_driver_gpio esp_driver_ledc perfmon esp_pm esp_driver_usb_serial_jtag app_update esp_wifi esp_netif esp_event esp_http_client mbedtls esp_http_server dns_server bt esp_adc
)

# Developer build (battery diary, flash-save records, traces) without editing main.c: idf.py -DTAMANEST_DEV=1 ...
if(TAMANEST_DEV)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_DEVLOG=1)
endif()
if(TAMANEST_SNAP)   # quick menu SNAPSHOT items (RAM + screen to SD:/snaps, for finding pet data addresses)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_RAMDUMP=3)
endif()

# 2026-12-03: the firmware is built for size (room for Bluetooth); main keeps -O2 (screen conversion, sound, emulator glue)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
idf_component_get_property(LVGL_LIB lvgl__lvgl COMPONENT_LIB)
target_compile_options(
    ${LVGL_LIB}
    PRIVATE
        -DLV_LVGL_H_INCLUDE_SIMPLE
        -Wno-attributes
)
if(TAMANEST_AUTOTEST)   # 2026-12-03: starts roms/on_magic_en.bin by itself, presses C every 1.5 s (with and without screen updates), no save
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_AUTOTEST=1)
endif()
if(TAMANEST_T18BENCH)   # T18 (Meets/On) speed test at start-up, ROM in SD:/t18/
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TL_T18BENCH=1)
endif()
