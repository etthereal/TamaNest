/* Meets / On: the toy's Bluetooth over the ESP32-S3's BLE (see t18_ble.h). TamaNest's own implementation of the design in
 * Rurounik's tg18_ble (TamaNest contribution, GPL-3.0): NimBLE peripheral "TMGC_meets", service 0xFFF0, 0xFFF1 notify
 * (game -> phone), 0xFFF2 write / write without response (phone -> game), queues in PSRAM, on only while the game wants to
 * be found. Every NimBLE callback runs in the NimBLE host task (core 0) and only touches queues and flags; the emulator
 * is only called from the emulator task (t18ble_service). */
#include "t18_ble.h"
#include "t18_game.h"
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "TamaNest";

/* main.c: lend the translator's fast memory to Bluetooth when it does not start without it, and take it back */
bool t18_bt_lend_memory(void);
void t18_bt_unlend_memory(void);
#define BT_NEED_FREE (44 * 1024)               /* internal RAM free before a start without lending (start took ~28 KB) */

#define RX_N 1024u          /* phone -> game: up to 60 bytes per write (MyMeets sends 20-byte chunks ~15 ms apart) */
#define RX_SZ 61u
#define TX_N 256u           /* game -> phone: up to 78 bytes per message (ATT MTU 81) */
#define TX_SZ 80u
static uint8_t *s_rx, *s_tx;                       /* PSRAM: [len][data] slots */
static volatile uint32_t s_rx_h, s_rx_t, s_tx_h, s_tx_t;
static volatile uint32_t s_rx_lost, s_tx_lost, s_rx_n, s_tx_n;

static volatile int s_conn = 0, s_sub = 0, s_synced = 0;
static volatile uint16_t s_conn_h = BLE_HS_CONN_HANDLE_NONE, s_mtu = 23;
static uint16_t s_tx_handle, s_rx_handle;
static uint8_t s_own_addr;
static volatile int s_state;                       /* 0 off, 1 on, 2 stopping (link closing), 3 starting, 4 stopped (helper done) */
static volatile int s_busy, s_start_ok;           /* (the helper task switches Bluetooth on / off: the emulator never waits for it) */
static int s_game_conn;                            /* what the game was told */
static bool s_lent;
static int64_t s_retry_at, s_off_since, s_stop_at;

bool t18ble_on(void) { return s_state != 0; }
void t18ble_stats(uint32_t *rx, uint32_t *tx, int *connected, int *subscribed) { *rx = s_rx_n; *tx = s_tx_n; *connected = s_conn; *subscribed = s_sub; }

static void rx_push(const uint8_t *d, uint32_t n)  /* host task */
{
    if (!s_rx || n == 0 || n > RX_SZ - 1u) return;
    if (s_rx_h - s_rx_t >= RX_N) { s_rx_lost++; return; }
    uint8_t *p = s_rx + (s_rx_h % RX_N) * RX_SZ;
    p[0] = (uint8_t)n; memcpy(p + 1, d, n);
    __asm__ volatile("memw");
    s_rx_h = s_rx_h + 1;
}
/* the core calls this (emulator task) with data the game sends to the phone */
void tg18_link_out(const uint8_t *d, int n)
{
    if (!s_tx || n <= 0) return;
    if (n > (int)TX_SZ - 2 || s_tx_h - s_tx_t >= TX_N) { s_tx_lost++; return; }
    uint8_t *p = s_tx + (s_tx_h % TX_N) * TX_SZ;
    p[0] = (uint8_t)n; memcpy(p + 1, d, (size_t)n);
    s_tx_h = s_tx_h + 1;
}
/* the board has no infrared for a visit to another toy: nothing comes, nothing goes */
void tg18_link_ir_out(uint8_t b) { (void)b; }
int tg18_link_ir_in(uint8_t *b) { (void)b; return 0; }
int tg18_link_ir_avail(void) { return 0; }

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn; (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && attr == s_rx_handle) {
        uint16_t len = OS_MBUF_PKTLEN(ctxt->om), got = 0;
        uint8_t buf[RX_SZ - 1];
        if (len < 1 || len > sizeof buf) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof buf, &got) != 0) return BLE_ATT_ERR_UNLIKELY;
        rx_push(buf, got);
        return 0;
    }
    return BLE_ATT_ERR_UNLIKELY;
}
static const struct ble_gatt_svc_def s_svcs[] = {
    {   .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = BLE_UUID16_DECLARE(0xFFF0),
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = BLE_UUID16_DECLARE(0xFFF1), .access_cb = chr_access, .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &s_tx_handle },
            { .uuid = BLE_UUID16_DECLARE(0xFFF2), .access_cb = chr_access, .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP, .val_handle = &s_rx_handle },
            { 0 } } },
    { 0 } };

static int gap_event(struct ble_gap_event *ev, void *arg);
static void adv_start(void)
{
    if (!s_synced || s_conn || s_state != 1) return;
    struct ble_hs_adv_fields f; memset(&f, 0, sizeof f);
    static const char name[] = "TMGC_meets";
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.name = (const uint8_t *)name; f.name_len = sizeof name - 1; f.name_is_complete = 1;
    static ble_uuid16_t u = BLE_UUID16_INIT(0xFFF0);
    f.uuids16 = &u; f.num_uuids16 = 1; f.uuids16_is_complete = 1;
    if (ble_gap_adv_set_fields(&f) != 0) return;
    struct ble_gap_adv_params p; memset(&p, 0, sizeof p);
    p.conn_mode = BLE_GAP_CONN_MODE_UND; p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = 32; p.itvl_max = 48;              /* 20-30 ms (default 30-60): the MyMeets app only searches for ~1 s,
                                                   * Windows missed TamaNest (idea from Rurounik's design, 2026-12-07) */
    ble_gap_adv_start(s_own_addr, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
}
static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) { s_conn_h = ev->connect.conn_handle; s_conn = 1; s_mtu = 23; }
        else adv_start();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = 0; s_sub = 0; s_conn_h = BLE_HS_CONN_HANDLE_NONE;
        adv_start();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_tx_handle) s_sub = ev->subscribe.cur_notify ? 1 : 0;
        break;
    case BLE_GAP_EVENT_MTU:
        s_mtu = ev->mtu.value;
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        adv_start();
        break;
    default: break;
    }
    return 0;
}
static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr);
    s_synced = 1;
    adv_start();
}
static void on_reset(int reason) { (void)reason; s_synced = 0; }
static void host_task(void *p) { (void)p; nimble_port_run(); nimble_port_freertos_deinit(); }

void t18ble_release(void)     /* (game end, Bluetooth already off: the queues' PSRAM back) */
{
    heap_caps_free(s_rx); s_rx = NULL; heap_caps_free(s_tx); s_tx = NULL;
}
static bool ble_start(void)
{
    size_t f0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), l0 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (!s_rx) s_rx = heap_caps_malloc(RX_N * RX_SZ, MALLOC_CAP_SPIRAM);
    if (!s_tx) s_tx = heap_caps_malloc(TX_N * TX_SZ, MALLOC_CAP_SPIRAM);
    if (!s_rx || !s_tx) return false;
    s_rx_h = s_rx_t = s_tx_h = s_tx_t = 0; s_conn = s_sub = s_synced = 0; s_conn_h = BLE_HS_CONN_HANDLE_NONE; s_game_conn = 0;
    esp_err_t e = nimble_port_init();
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "MyMeets: Bluetooth did not start (%s; internal RAM free %u, largest %u)", esp_err_to_name(e), (unsigned)f0, (unsigned)l0);
        return false;
    }
    ble_hs_cfg.sync_cb = on_sync; ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_init(); ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) != 0 || ble_gatts_add_svcs(s_svcs) != 0) ESP_LOGW(TAG, "MyMeets: Bluetooth service not added");
    ble_svc_gap_device_name_set("TMGC_meets");
    s_state = 1;
    nimble_port_freertos_init(host_task);
    ESP_LOGI(TAG, "MyMeets: Bluetooth on as TMGC_meets%s | internal RAM free %u -> %u (largest %u)", s_lent ? " (translator paused: its memory lent)" : "",
             (unsigned)f0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return true;
}
static void ble_end(void)                         /* (helper task, or the UI task when the game ends) */
{
    nimble_port_stop();
    nimble_port_deinit();
    s_conn = s_sub = s_synced = 0; s_conn_h = BLE_HS_CONN_HANDLE_NONE;
    ESP_LOGI(TAG, "MyMeets: Bluetooth off (%lu to the game, %lu to the phone, lost %lu / %lu) | internal RAM free %u", (unsigned long)s_rx_n, (unsigned long)s_tx_n,
             (unsigned long)s_rx_lost, (unsigned long)s_tx_lost, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}
static void ctl_task(void *arg)
{
    if ((intptr_t)arg == 1) s_start_ok = ble_start(); else ble_end();
    s_busy = 0;
    vTaskDelete(NULL);
}
static bool ctl(int op)
{
    s_busy = 1;
    if (xTaskCreatePinnedToCore(ctl_task, "mymeets", 4096, (void *)(intptr_t)op, 5, NULL, 0) != pdPASS) { s_busy = 0; return false; }
    return true;
}
/* the game ended (UI task; the emulator task has stopped): Bluetooth off now */
void t18ble_stop_now(void)
{
    while (s_busy) vTaskDelay(pdMS_TO_TICKS(10));
    if (s_state == 1 || s_state == 2) {
        uint16_t h = s_conn_h;
        ble_gap_adv_stop();
        if (s_conn && h != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(h, BLE_ERR_REM_USER_CONN_TERM);
        ble_end();
    }
    s_state = 0;
    if (s_lent) { t18_bt_unlend_memory(); s_lent = false; }
}

void t18ble_service(void)
{
    if (s_busy) return;                            /* (the helper is switching Bluetooth on / off) */
    int64_t now = esp_timer_get_time();
    int disc = t18g_ble_discoverable();
    if (s_state == 0) {
        if (disc && now >= s_retry_at) {
            /* Bluetooth needs ~30 KB of internal RAM: when that is short, borrow the translator's memory first instead
             * of letting the start fail half-way (2026-12-07: a failed start could take TamaNest down) */
            if (!s_lent && heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < BT_NEED_FREE && t18_bt_lend_memory()) {
                s_lent = true;
                ESP_LOGI(TAG, "MyMeets: internal RAM short - translator memory lent before Bluetooth starts");
            }
            s_state = 3; s_off_since = 0; if (!ctl(1)) { s_state = 0; s_retry_at = now + 2000000; }
        }
        return;
    }
    if (s_state == 3) {                            /* the helper has tried */
        if (s_start_ok) { s_state = 1; return; }
        s_state = 0;
        if (!s_lent && t18_bt_lend_memory()) { s_lent = true; s_retry_at = now; }   /* not enough fast memory: the translator's, then again */
        else { s_retry_at = now + 2000000; if (s_lent) { t18_bt_unlend_memory(); s_lent = false; } }
        return;
    }
    if (s_state == 2) {
        if (now >= s_stop_at) {
            if (s_game_conn) { t18g_ble_connect(0); s_game_conn = 0; t18rec_ble(0, 0, 0); }
            s_state = 4; if (!ctl(2)) { ble_end(); s_busy = 0; }
        }
        return;
    }
    if (s_state == 4) {                            /* off: the memory back */
        s_state = 0;
        if (s_lent) { t18_bt_unlend_memory(); s_lent = false; }
        return;
    }
    /* the game learns of a phone when it connects (before it subscribes, as with the real module) */
    int c = s_conn;
    if (c != s_game_conn) { t18g_ble_connect(c); s_game_conn = c; t18rec_ble(c, 0, 0); ESP_LOGI(TAG, "MyMeets: phone %s", c ? "connected" : "disconnected"); }
    /* phone -> game, in order; when the game's module queue is full the rest waits */
    for (int k = 0; k < 4 && s_rx_t != s_rx_h; k++) {
        const uint8_t *p = s_rx + (s_rx_t % RX_N) * RX_SZ;
        if (!t18g_ble_from_phone(p + 1, p[0])) break;
        t18rec_ble(2, p + 1, p[0]);
        s_rx_t = s_rx_t + 1; s_rx_n++;
    }
    /* game -> phone: notifications once the phone listens; kept while the stack is busy */
    if (!c) s_tx_t = s_tx_h;                       /* nobody to send to */
    else if (s_sub)
        for (int k = 0; k < 8 && s_tx_t != s_tx_h; k++) {
            const uint8_t *p = s_tx + (s_tx_t % TX_N) * TX_SZ;
            if (p[0] + 3u > s_mtu) { s_tx_lost++; s_tx_t = s_tx_t + 1; ESP_LOGW(TAG, "MyMeets: message of %u bytes, the phone's limit is %u", p[0], (unsigned)(s_mtu - 3)); continue; }
            struct os_mbuf *om = ble_hs_mbuf_from_flat(p + 1, p[0]);
            if (!om) break;
            int rc = ble_gatts_notify_custom(s_conn_h, s_tx_handle, om);
            if (rc != 0) break;                    /* (busy: again next time) */
            s_tx_t = s_tx_t + 1; s_tx_n++;
        }
    /* the game no longer wants to be found: 2 s for the last answers, then off */
    if (disc) s_off_since = 0;
    else if (!s_off_since) s_off_since = now;
    else if (now - s_off_since > 2000000 && (s_tx_t == s_tx_h || !c)) {
        uint16_t h = s_conn_h;
        ble_gap_adv_stop();
        if (c && h != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(h, BLE_ERR_REM_USER_CONN_TERM);
        s_state = 2; s_stop_at = now + 300000;
    }
}
