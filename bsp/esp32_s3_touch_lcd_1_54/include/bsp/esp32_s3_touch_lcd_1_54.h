#pragma once
/* TamaNest board support for the Waveshare ESP32-S3-Touch-LCD-1.54 (pins from Waveshare's own examples,
 * github.com/waveshareteam/ESP32-S3-Touch-LCD-1.54). Same functions as TamaNest's AMOLED 2.16 board support. */
#include "sdkconfig.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/sdmmc_host.h"
#include "driver/i2s_std.h"
#include "bsp/config.h"
#include "bsp/display.h"
#include "esp_codec_dev.h"
#include "lvgl.h"
#include "esp_lv_adapter.h"

#define TAMANEST_BOARD_NAME   "ESP32-S3-Touch-LCD-1.54"
#define BSP_CAPS_DISPLAY        1
#define BSP_CAPS_TOUCH          1
#define BSP_CAPS_AUDIO          1
#define BSP_CAPS_AUDIO_SPEAKER  1
#define BSP_CAPS_AUDIO_MIC      0
#define BSP_CAPS_SDCARD         1

#define BSP_I2C_SCL           (GPIO_NUM_41)
#define BSP_I2C_SDA           (GPIO_NUM_42)
#define BSP_I2S_MCLK          (GPIO_NUM_8)
#define BSP_I2S_SCLK          (GPIO_NUM_9)
#define BSP_I2S_LCLK          (GPIO_NUM_10)
#define BSP_I2S_DOUT          (GPIO_NUM_12)
#define BSP_I2S_DSIN          (GPIO_NUM_11)
#define BSP_POWER_AMP_IO      (GPIO_NUM_7)
#define BSP_LCD_MOSI          (GPIO_NUM_39)
#define BSP_LCD_SCLK          (GPIO_NUM_38)
#define BSP_LCD_CS            (GPIO_NUM_21)
#define BSP_LCD_DC            (GPIO_NUM_45)
#define BSP_LCD_RST           (GPIO_NUM_40)
#define BSP_LCD_BACKLIGHT     (GPIO_NUM_46)
#define BSP_LCD_TOUCH_RST     (GPIO_NUM_47)
#define BSP_LCD_TOUCH_INT     (GPIO_NUM_48)
#define BSP_SD_CLK            (GPIO_NUM_16)
#define BSP_SD_CMD            (GPIO_NUM_15)
#define BSP_SD_D0             (GPIO_NUM_17)
#define BSP_SD_D1             (GPIO_NUM_18)
#define BSP_SD_D2             (GPIO_NUM_13)
#define BSP_SD_D3             (GPIO_NUM_14)
/* keys: BOOT, PWR, PLUS (all pressed = low); power latch (high = stay on when on battery), charging (low), battery ADC */
#define BSP_KEY_BOOT          (GPIO_NUM_0)
#define BSP_KEY_PWR           (GPIO_NUM_5)
#define BSP_KEY_PLUS          (GPIO_NUM_4)
#define BSP_POWER_LATCH       (GPIO_NUM_2)
#define BSP_CHARGE_STAT       (GPIO_NUM_3)
#define BSP_BATTERY_ADC       (GPIO_NUM_1)

#ifdef __cplusplus
extern "C" {
#endif
#define BSP_I2C_NUM     CONFIG_BSP_I2C_NUM
esp_err_t bsp_i2c_init(void);
esp_err_t bsp_i2c_deinit(void);
i2c_master_bus_handle_t bsp_i2c_get_handle(void);
esp_err_t bsp_audio_init(const i2s_std_config_t *i2s_config);
esp_codec_dev_handle_t bsp_audio_codec_speaker_init(void);
#define BSP_SD_MOUNT_POINT      CONFIG_BSP_SD_MOUNT_POINT
extern sdmmc_card_t *bsp_sdcard;
esp_err_t bsp_sdcard_mount(void);
esp_err_t bsp_sdcard_init_raw(void);
esp_err_t bsp_sdcard_unmount(void);
/* keep the board switched on when it runs on battery (call first thing at start-up) */
void bsp_power_latch(bool on);
#define BSP_LCD_SPI_NUM            (SPI2_HOST)
typedef struct {
    esp_lv_adapter_config_t          lv_adapter_cfg;
    esp_lv_adapter_rotation_t        rotation;
    esp_lv_adapter_tear_avoid_mode_t tear_avoid_mode;
    struct {
        unsigned int swap_xy;
        unsigned int mirror_x;
        unsigned int mirror_y;
    } touch_flags;
} bsp_display_cfg_t;
lv_display_t *bsp_display_start(void);
lv_display_t *bsp_display_start_with_config(bsp_display_cfg_t *cfg);
lv_indev_t *bsp_display_get_input_dev(void);
bool bsp_display_lock(uint32_t timeout_ms);
void bsp_display_unlock(void);
esp_lcd_panel_io_handle_t bsp_display_get_io(void);
#ifdef __cplusplus
}
#endif
