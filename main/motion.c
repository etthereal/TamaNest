/* TamaNest motion sensor (2026-12-07): the QMI8658 on both boards (I2C 0x6B, some boards 0x6A), used only while a
 * classic toy with a shake input is in its shake activity (Tamaotch). Everything else keeps it powered down
 * (see "Unused chips powered down" in main.c). Accelerometer only, +/-4 g (8192 per g), about 125 samples/s.
 * Registers (QMI8658 data sheet): 0x00 WHO_AM_I = 0x05, 0x02 CTRL1 (bit 6 address auto-increment, bit 0 sensors
 * and oscillator off), 0x03 CTRL2 (accelerometer range / rate), 0x08 CTRL7 (bit 0 accelerometer on), 0x35..0x3A
 * acceleration X, Y, Z (little-endian). */
#include "motion.h"
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "TamaNest";
static i2c_master_dev_handle_t s_dev;
static bool s_on, s_missing;
static int16_t s_prev[3];
static int s_warm;
static int64_t s_quiet_until, s_next_jolt;

static bool wr(uint8_t reg, uint8_t v) { uint8_t b[2] = { reg, v }; return i2c_master_transmit(s_dev, b, 2, 20) == ESP_OK; }
static bool rd(uint8_t reg, uint8_t *out, size_t n) { return i2c_master_transmit_receive(s_dev, &reg, 1, out, n, 20) == ESP_OK; }

bool motion_on(void)
{
    if (s_on) return true;
    if (s_missing) return false;
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) { s_missing = true; return false; }
    if (!s_dev) {
        for (uint8_t a = 0x6B; a >= 0x6A && !s_dev; a--) {
            if (i2c_master_probe(bus, a, 20) != ESP_OK) continue;
            i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = a, .scl_speed_hz = 400000 };
            if (i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) { s_dev = NULL; continue; }
            uint8_t id = 0;
            if (!rd(0x00, &id, 1) || id != 0x05) { i2c_master_bus_rm_device(s_dev); s_dev = NULL; }
        }
        if (!s_dev) { s_missing = true; ESP_LOGW(TAG, "Motion sensor: not found (A and C together still shake)"); return false; }
    }
    /* sensors off while configuring, oscillator on + address auto-increment, +/-4 g at ~125 Hz, accelerometer on */
    if (!wr(0x08, 0x00) || !wr(0x02, 0x40) || !wr(0x03, 0x16) || !wr(0x08, 0x01)) {
        ESP_LOGW(TAG, "Motion sensor: could not switch it on");
        return false;
    }
    s_on = true; s_warm = 0;
    s_quiet_until = esp_timer_get_time() + 60000;       /* (the first samples after switching on are not used) */
    ESP_LOGI(TAG, "Motion sensor on");
    return true;
}

void motion_off(void)
{
    if (!s_on) return;
    uint8_t c1 = 0x40;
    wr(0x08, 0x00);
    rd(0x02, &c1, 1);
    wr(0x02, c1 | 1);                                    /* oscillator off again (as at start-up) */
    s_on = false;
    ESP_LOGI(TAG, "Motion sensor off");
}

bool motion_sample(int16_t a[3])
{
    uint8_t b[6];
    if (!s_on || !rd(0x35, b, 6)) return false;
    for (int k = 0; k < 3; k++) a[k] = (int16_t)(b[2 * k] | (b[2 * k + 1] << 8));
    return true;
}

void motion_keys(void) { s_quiet_until = esp_timer_get_time() + 120000; }

/* One jolt = a sharp change between two samples (at least 0.35 g) while the total is clearly away from 1 g
 * (above 1.25 g or below 0.75 g): a shake or a tap on the case, not a slow tilt (thresholds from Rurounik's
 * classic motion filter, 2026-12-08; were 0.4 / 1.3 / 0.7 g). At most one per gap_ms (Tamaotch 300: the game
 * takes a burst of pulses per shake; case taps 140). Pressing a button also jolts the board, so samples near a
 * key press are ignored. */
bool motion_jolt(int gap_ms)
{
    if (!s_on) return false;
    uint8_t b[6];
    if (!rd(0x35, b, 6)) return false;
    int16_t a[3];
    for (int k = 0; k < 3; k++) a[k] = (int16_t)(b[2 * k] | (b[2 * k + 1] << 8));
    int64_t d2 = 0, m2 = 0;
    for (int k = 0; k < 3; k++) { const int32_t d = a[k] - s_prev[k]; d2 += (int64_t)d * d; m2 += (int64_t)a[k] * a[k]; }
    memcpy(s_prev, a, sizeof a);
    const int64_t now = esp_timer_get_time();
    if (s_warm < 3) { s_warm++; return false; }
    if (now < s_quiet_until || now < s_next_jolt) return false;
    const int64_t D = 2867, HI = 10240, LO = 6144;       /* 0.35 g, 1.25 g, 0.75 g */
    if (d2 >= D * D && (m2 >= HI * HI || m2 <= LO * LO)) { s_next_jolt = now + (int64_t)gap_ms * 1000; return true; }
    return false;
}
