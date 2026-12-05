# Board support (Waveshare ESP32-S3-Touch-AMOLED-2.16)

Copy of Waveshare's BSP component `waveshare/esp32_s3_touch_amoled_2_16` 2.0.1 (Apache-2.0, see its LICENSE),
used instead of the downloaded one (`override_path` in main/idf_component.yml) because TamaNest changes it:

- `bsp_display_get_io()` added (panel IO handle).
- The microphone (I2S RX) channel is not enabled: its power lock kept the chip out of light sleep.
- LVGL draw band 16 rows instead of 50 (each menu screen flush needs a 15 KB internal DMA block, not 48 KB).
- `bsp_sdcard_init_raw()` added: starts the SD card without its file system (USB DRIVE can then show a card TamaNest
  cannot read, e.g. exFAT, so it can be reformatted on a computer).

# Board support (Waveshare ESP32-S3-Touch-LCD-1.54)

`bsp/esp32_s3_touch_lcd_1_54` (2026-12-04) is TamaNest's own board support for the 1.54-inch LCD board, with the
same functions as the AMOLED one. Pins and the panel / backlight / battery set-up follow Waveshare's examples
(github.com/waveshareteam/ESP32-S3-Touch-LCD-1.54, Apache-2.0); the audio and SD parts follow the AMOLED board
support above. TamaNest still draws a 480 x 480 screen: the board support keeps a full-size copy and shows it on the
240 x 240 ST7789 panel at half size (each 2 x 2 block averaged). Touch (CST816S) is read straight from its registers.
Build: `idf.py -B build-lcd154 -DTAMANEST_BOARD=lcd154 -DSDKCONFIG=sdkconfig.lcd154 build` (binary tamanest_lcd154.bin).
