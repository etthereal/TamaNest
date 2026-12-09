/* Battery on the Waveshare ESP32-S3-Touch-LCD-1.54 (2026-12-04): no fuel gauge chip. The battery voltage comes through
 * a divider (x3) to GPIO1 (ADC1 channel 0), the charger's status pin GPIO3 is low while charging, and GPIO2 holds the
 * power switch on (Waveshare's bsp_power_manager.c). The percentage is estimated from the voltage. */
#include "rtc_pcf85063.h"
#include "battery_axp2101.h"
#include "bsp/esp-bsp.h"
#if CONFIG_TAMANEST_BOARD_LCD154
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static bool s_init, s_cal;

static void bat_init(void)
{
    if (s_init) return;
    s_init = true;
    gpio_config_t io = { .pin_bit_mask = 1ULL << BSP_CHARGE_STAT, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&io);
    adc_oneshot_unit_init_cfg_t uc = { .unit_id = ADC_UNIT_1, .ulp_mode = ADC_ULP_MODE_DISABLE };
    if (adc_oneshot_new_unit(&uc, &s_adc) != ESP_OK) { s_adc = NULL; return; }
    adc_oneshot_chan_cfg_t cc = { .bitwidth = ADC_BITWIDTH_DEFAULT, .atten = ADC_ATTEN_DB_12 };
    adc_oneshot_config_channel(s_adc, ADC_CHANNEL_0, &cc);
    adc_cali_curve_fitting_config_t cal = { .unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_0, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    s_cal = adc_cali_create_scheme_curve_fitting(&cal, &s_cali) == ESP_OK;
}

int battery_mv(void)
{
    bat_init();
    if (!s_adc) return 0;
    int sum = 0, n = 0;
    for (int i = 0; i < 8; i++) {
        int raw = 0, mv = 0;
        if (adc_oneshot_read(s_adc, ADC_CHANNEL_0, &raw) != ESP_OK) continue;
        if (s_cal && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) sum += mv; else sum += raw * 3100 / 4095;
        n++;
    }
    return n ? sum / n * 3 : 0;
}

static int pct_from_mv(int mv)
{
    static const int T[][2] = { { 3300, 0 }, { 3500, 5 }, { 3600, 10 }, { 3700, 25 }, { 3750, 40 }, { 3800, 55 },
                                { 3900, 70 }, { 4000, 82 }, { 4100, 92 }, { 4180, 100 } };
    if (mv <= T[0][0]) return 0;
    for (unsigned i = 1; i < sizeof T / sizeof T[0]; i++)
        if (mv < T[i][0]) return T[i - 1][1] + (mv - T[i - 1][0]) * (T[i][1] - T[i - 1][1]) / (T[i][0] - T[i - 1][0]);
    return 100;
}

bool battery_read(int *pct, bool *charging)
{
    int mv = battery_mv();
    if (!mv) return false;
    bool ch = gpio_get_level(BSP_CHARGE_STAT) == 0;
    int p = pct_from_mv(ch ? mv - 120 : mv);       /* (charging lifts the voltage) */
    static int last = -1;                          /* smoothed, so the icon does not jump */
    if (last < 0 || ch) last = p; else if (p < last) last = (last * 3 + p) / 4;
    if (pct) *pct = last;
    if (charging) *charging = ch;
    return true;
}

/* no VBUS pin: charging, or a computer talking to the USB port, means USB power */
bool battery_usb_power(void)
{
    bat_init();
    return gpio_get_level(BSP_CHARGE_STAT) == 0 || usb_serial_jtag_is_connected();
}

void battery_power_off(void)
{
    rtc_save_time();                               /* no clock chip: start from this time next power-on */
    bsp_power_latch(false);                        /* on battery the board switches off; on USB it stays on */
}
#endif
