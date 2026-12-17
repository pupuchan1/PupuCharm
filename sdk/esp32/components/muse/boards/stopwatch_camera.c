/*
 * M5Stack StopWatch external Grove UART camera driver (AtomS3R-CAM).
 *
 * Wiring over standard 1:1 Grove HY2.0-4P cable:
 *   GND (Black)  <-> GND
 *   5V  (Red)    <-> M5PM1 5V boost (PMIC_PWR_5V_OUT)
 *   G10 (White)  <-  AtomS3R-CAM G2 (TX)
 *   G11 (Yellow) ->  AtomS3R-CAM G1 (RX)
 */

#include "stopwatch_camera.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "muse_board.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "rom/tjpgd.h"

static const char *TAG = "stopwatch.cam";

/* Hardware-verified Grove HY2.0-4P UART pins:
 *   StopWatch G11 (TX) -> AtomS3R-CAM G1 (RX)
 *   StopWatch G10 (RX) <- AtomS3R-CAM G2 (TX)
 */
#define GROVE_UART_PORT    UART_NUM_1
#define GROVE_UART_TX_PIN  GPIO_NUM_11
#define GROVE_UART_RX_PIN  GPIO_NUM_10
#define GROVE_UART_BAUD    921600

#define PROTO_MAGIC_0     0xAA
#define PROTO_MAGIC_1     0x55

#define CMD_PING          0x01
#define CMD_PREVIEW_ON    0x02
#define CMD_PREVIEW_OFF   0x03
#define CMD_CAPTURE       0x04

#define PKT_PREVIEW_JPEG  0x01
#define PKT_STILL_JPEG    0x02
#define PKT_READY         0x81
#define PKT_ERROR         0x82

#define MAX_JPEG_BYTES    (160 * 1024)
#define PANEL_SIZE        466
#define CAMERA_JPEG_POOL  3100
#define CAMERA_MCU_PIXELS (16 * 16)

static SemaphoreHandle_t s_lock;
static uint8_t *s_last_preview;
static size_t s_last_preview_len;
static uint8_t *s_pending_jpeg;
static size_t s_pending_jpeg_len;

static atomic_bool s_preview_active;
static atomic_bool s_frozen;         /* true while showing captured still photo for review */
static atomic_bool s_stop_req;
static atomic_bool s_capture_req;
static atomic_bool s_retake_req;
static atomic_bool s_task_running;
static atomic_bool s_busy;
static SemaphoreHandle_t s_task_done;

typedef struct {
    const uint8_t *data;
    size_t length;
    size_t offset;
    int x_off;
    int y_off;
} jpeg_ctx_t;

static void ensure_locks(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (!s_task_done) {
        s_task_done = xSemaphoreCreateBinary();
    }
}

static uint16_t crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static char *to_base64(const uint8_t *jpeg, size_t len)
{
    if (!jpeg || len == 0) return NULL;
    size_t cap = (len + 2) / 3 * 4 + 1;
    size_t out = 0;
    char *b64 = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!b64) return NULL;
    if (mbedtls_base64_encode((unsigned char *)b64, cap, &out, jpeg, len) != 0) {
        free(b64);
        return NULL;
    }
    b64[out] = '\0';
    return b64;
}

static UINT jpeg_read_cb(JDEC *jd, BYTE *buffer, UINT count)
{
    jpeg_ctx_t *ctx = (jpeg_ctx_t *)jd->device;
    size_t remain = ctx->length - ctx->offset;
    if (count > remain) count = remain;
    if (buffer && count) {
        memcpy(buffer, ctx->data + ctx->offset, count);
    }
    ctx->offset += count;
    return count;
}

static UINT jpeg_draw_cb(JDEC *jd, void *bitmap, JRECT *rect)
{
    jpeg_ctx_t *ctx = (jpeg_ctx_t *)jd->device;
    int sx = (int)rect->left + ctx->x_off;
    int sy = (int)rect->top + ctx->y_off;
    int ex = (int)rect->right + ctx->x_off;
    int ey = (int)rect->bottom + ctx->y_off;

    int cl = sx < 0 ? 0 : sx;
    int ct = sy < 0 ? 0 : sy;
    int cr = ex >= PANEL_SIZE ? PANEL_SIZE - 1 : ex;
    int cb = ey >= PANEL_SIZE ? PANEL_SIZE - 1 : ey;
    if (cl > cr || ct > cb) return 1;

    int src_w = rect->right - rect->left + 1;
    int w = cr - cl + 1;
    int h = cb - ct + 1;
    if (w * h > CAMERA_MCU_PIXELS) return 0;

    uint16_t pixels[CAMERA_MCU_PIXELS];
    uint8_t *pixel_bytes = (uint8_t *)pixels;
    const uint8_t *rgb = (const uint8_t *)bitmap;
    for (int y = ct; y <= cb; y++) {
        for (int x = cl; x <= cr; x++) {
            size_t si = ((size_t)(y - sy) * (size_t)src_w + (size_t)(x - sx)) * 3;
            size_t di = ((size_t)(y - ct) * (size_t)w + (size_t)(x - cl)) * 2;
            uint16_t px = ((rgb[si] & 0xF8) << 8) | ((rgb[si + 1] & 0xFC) << 3) | (rgb[si + 2] >> 3);
            pixel_bytes[di] = px >> 8;
            pixel_bytes[di + 1] = px & 0xFF;
        }
    }
    muse_ui_image_draw(cl, ct, w, h, pixels);
    return 1;
}

static void preview_draw(const uint8_t *jpeg, size_t len)
{
    void *pool = heap_caps_malloc(CAMERA_JPEG_POOL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pool) return;
    jpeg_ctx_t ctx = { .data = jpeg, .length = len, .offset = 0, .x_off = 0, .y_off = 0 };
    JDEC jd = { 0 };
    if (jd_prepare(&jd, jpeg_read_cb, pool, CAMERA_JPEG_POOL, &ctx) == JDR_OK) {
        BYTE scale = 0;
        int out_w = jd.width;
        int out_h = jd.height;
        while ((out_w > PANEL_SIZE || out_h > PANEL_SIZE) && scale < 3) {
            scale++;
            out_w >>= 1;
            out_h >>= 1;
        }
        ctx.x_off = (PANEL_SIZE - out_w) / 2;
        /* Shift preview up slightly so the button guide sits cleanly below it. */
        ctx.y_off = (out_h <= 260) ? 76 : (PANEL_SIZE - out_h) / 2;
        jd_decomp(&jd, jpeg_draw_cb, scale);
    }
    free(pool);
}

static void grove_uart_send_cmd(uint8_t cmd, uint8_t arg)
{
    uint8_t pkt[4] = { PROTO_MAGIC_0, PROTO_MAGIC_1, cmd, arg };
    uart_write_bytes(GROVE_UART_PORT, (const char *)pkt, sizeof(pkt));
}

static esp_err_t grove_camera_power_on(void)
{
    esp_err_t err = stopwatch_grove_power_set(true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "grove 5V on failed: %s", esp_err_to_name(err));
        return err;
    }

    const uart_config_t ucfg = {
        .baud_rate = GROVE_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (!uart_is_driver_installed(GROVE_UART_PORT)) {
        err = uart_driver_install(GROVE_UART_PORT, 16384, 512, 0, NULL, 0);
        if (err != ESP_OK) {
            stopwatch_grove_power_set(false);
            return err;
        }
    }
    uart_param_config(GROVE_UART_PORT, &ucfg);
    uart_set_pin(GROVE_UART_PORT, GROVE_UART_TX_PIN, GROVE_UART_RX_PIN,
                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    uart_flush_input(GROVE_UART_PORT);
    return ESP_OK;
}

static void grove_camera_power_off(void)
{
    if (uart_is_driver_installed(GROVE_UART_PORT)) {
        grove_uart_send_cmd(CMD_PREVIEW_OFF, 0);
        uart_wait_tx_done(GROVE_UART_PORT, pdMS_TO_TICKS(50));
        uart_driver_delete(GROVE_UART_PORT);
    }
    /* Park Grove signal lines floating before cutting 5V to avoid back-powering AtomS3R-CAM. */
    gpio_set_direction(GROVE_UART_TX_PIN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(GROVE_UART_TX_PIN, GPIO_FLOATING);
    gpio_set_direction(GROVE_UART_RX_PIN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(GROVE_UART_RX_PIN, GPIO_FLOATING);
    stopwatch_grove_power_set(false);
}

static bool uart_read_exact(uint8_t *buf, size_t len, int timeout_ms)
{
    size_t got = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (got < len) {
        int remain_ms = (int)((deadline - esp_timer_get_time()) / 1000);
        if (remain_ms <= 0) return false;
        int wait = remain_ms > 50 ? 50 : remain_ms;
        int n = uart_read_bytes(GROVE_UART_PORT, buf + got, len - got, pdMS_TO_TICKS(wait));
        if (n > 0) {
            got += (size_t)n;
        }
    }
    return true;
}

/* Read one framed packet from AtomS3R-CAM. On success, *payload_out (if len > 0) is PSRAM malloc'd. */
static bool read_packet(uint8_t *type_out, uint8_t **payload_out, size_t *len_out, int timeout_ms)
{
    *payload_out = NULL;
    *len_out = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    int sync = 0;

    while (esp_timer_get_time() < deadline) {
        if (atomic_load(&s_stop_req)) return false;
        uint8_t b = 0;
        int n = uart_read_bytes(GROVE_UART_PORT, &b, 1, pdMS_TO_TICKS(20));
        if (n <= 0) continue;
        if (sync == 0) {
            if (b == PROTO_MAGIC_0) sync = 1;
        } else {
            if (b == PROTO_MAGIC_1) {
                uint8_t hdr[8];
                if (!uart_read_exact(hdr, sizeof(hdr), 200)) {
                    sync = 0;
                    continue;
                }
                uint8_t type = hdr[0];
                uint32_t len = (uint32_t)hdr[2] | ((uint32_t)hdr[3] << 8) |
                               ((uint32_t)hdr[4] << 16) | ((uint32_t)hdr[5] << 24);
                uint16_t rx_crc = (uint16_t)hdr[6] | ((uint16_t)hdr[7] << 8);

                if (len > MAX_JPEG_BYTES) {
                    ESP_LOGW(TAG, "dropping oversized packet (%lu B)", (unsigned long)len);
                    uart_flush_input(GROVE_UART_PORT);
                    sync = 0;
                    continue;
                }
                uint8_t *buf = NULL;
                if (len > 0) {
                    buf = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (!buf) {
                        ESP_LOGW(TAG, "OOM for %lu B packet", (unsigned long)len);
                        uart_flush_input(GROVE_UART_PORT);
                        return false;
                    }
                    int body_timeout = 500 + (int)(len / 40);
                    if (!uart_read_exact(buf, len, body_timeout)) {
                        free(buf);
                        sync = 0;
                        continue;
                    }
                    uint16_t calc_crc = crc16_ccitt(buf, len);
                    if (calc_crc != rx_crc) {
                        ESP_LOGW(TAG, "CRC mismatch (got %04x, want %04x, len %lu)",
                                 rx_crc, calc_crc, (unsigned long)len);
                        free(buf);
                        sync = 0;
                        continue;
                    }
                }
                *type_out = type;
                *payload_out = buf;
                *len_out = len;
                return true;
            } else {
                sync = (b == PROTO_MAGIC_0) ? 1 : 0;
            }
        }
    }
    return false;
}

static bool wait_for_ready_once(int tx_pin, int rx_pin, int timeout_ms)
{
    uart_set_pin(GROVE_UART_PORT, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    uart_flush_input(GROVE_UART_PORT);
    ESP_LOGI(TAG, "probing AtomS3R-CAM (TX=G%d RX=G%d, baud=%d)", tx_pin, rx_pin, GROVE_UART_BAUD);

    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    int64_t last_ping = 0;
    int total_rx = 0;
    uint8_t sample[16] = { 0 };
    int sample_n = 0;
    int sync = 0;

    while (esp_timer_get_time() < deadline && !atomic_load(&s_stop_req)) {
        int64_t now = esp_timer_get_time();
        if (now - last_ping >= 250000) {
            last_ping = now;
            grove_uart_send_cmd(CMD_PING, 0);
        }
        uint8_t b = 0;
        int n = uart_read_bytes(GROVE_UART_PORT, &b, 1, pdMS_TO_TICKS(20));
        if (n <= 0) continue;
        total_rx++;
        if (sample_n < (int)sizeof(sample)) sample[sample_n++] = b;

        if (sync == 0) {
            if (b == PROTO_MAGIC_0) sync = 1;
        } else {
            if (b == PROTO_MAGIC_1) {
                uint8_t hdr[8];
                if (uart_read_exact(hdr, sizeof(hdr), 200)) {
                    uint8_t type = hdr[0];
                    uint32_t len = (uint32_t)hdr[2] | ((uint32_t)hdr[3] << 8) |
                                   ((uint32_t)hdr[4] << 16) | ((uint32_t)hdr[5] << 24);
                    ESP_LOGI(TAG, "got pkt type=0x%02x len=%lu on TX=G%d RX=G%d",
                             type, (unsigned long)len, tx_pin, rx_pin);
                    if (type == PKT_READY) {
                        return true;
                    }
                    if (type == PKT_ERROR) {
                        ESP_LOGW(TAG, "AtomS3R-CAM reported sensor error (PKT_ERROR)!");
                        return false;
                    }
                }
                sync = 0;
            } else {
                sync = (b == PROTO_MAGIC_0) ? 1 : 0;
            }
        }
    }
    ESP_LOGW(TAG, "probe timeout TX=G%d RX=G%d: total_rx=%d first=%02x %02x %02x %02x %02x %02x %02x %02x",
             tx_pin, rx_pin, total_rx,
             sample[0], sample[1], sample[2], sample[3],
             sample[4], sample[5], sample[6], sample[7]);
    return false;
}

static bool wait_for_ready(int timeout_ms)
{
    return wait_for_ready_once(GROVE_UART_TX_PIN, GROVE_UART_RX_PIN, timeout_ms);
}

static void save_pending_jpeg(const uint8_t *jpeg, size_t len)
{
    uint8_t *copy = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    memcpy(copy, jpeg, len);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_pending_jpeg);
    s_pending_jpeg = copy;
    s_pending_jpeg_len = len;
    xSemaphoreGive(s_lock);
}

static void preview_task(void *arg)
{
    (void)arg;
    atomic_store(&s_task_running, true);
    muse_state_set_caption("%s", "");
    muse_ui_image_hide();
    muse_board->display_lock(-1);
    muse_ui_show_face();
    muse_board->display_unlock();
    muse_ui_camera_guide("カメラ起動中...\n黄長押し: キャンセル");

    if (grove_camera_power_on() != ESP_OK) {
        muse_ui_camera_guide("給電エラー");
        vTaskDelay(pdMS_TO_TICKS(1200));
        goto cleanup;
    }

    if (!wait_for_ready(5000)) {
        if (!atomic_load(&s_stop_req)) {
            ESP_LOGW(TAG, "AtomS3R-CAM did not respond");
            muse_ui_camera_guide("カメラが見つかりません");
            vTaskDelay(pdMS_TO_TICKS(1500));
        }
        goto cleanup;
    }

    ESP_LOGI(TAG, "AtomS3R-CAM ready, starting live preview");
    muse_ui_camera_guide("青1回: 撮影 / 黄長押し: 閉じる");
    grove_uart_send_cmd(CMD_PREVIEW_ON, 0);

    bool awaiting_still = false;
    int64_t still_deadline_us = 0;
    uint32_t preview_frames = 0;

    while (!atomic_load(&s_stop_req)) {
        if (atomic_exchange(&s_retake_req, false)) {
            atomic_store(&s_frozen, false);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            free(s_pending_jpeg);
            s_pending_jpeg = NULL;
            s_pending_jpeg_len = 0;
            xSemaphoreGive(s_lock);
            muse_ui_camera_guide("青1回: 撮影 / 黄長押し: 閉じる");
            grove_uart_send_cmd(CMD_PREVIEW_ON, 0);
        }

        if (atomic_exchange(&s_capture_req, false)) {
            ESP_LOGI(TAG, "shutter requested");
            muse_ui_camera_guide("撮影中...");
            grove_uart_send_cmd(CMD_CAPTURE, 0);
            awaiting_still = true;
            still_deadline_us = esp_timer_get_time() + 3000000;
        }

        uint8_t type = 0;
        uint8_t *data = NULL;
        size_t len = 0;
        if (!read_packet(&type, &data, &len, 150)) {
            if (awaiting_still && esp_timer_get_time() >= still_deadline_us) {
                awaiting_still = false;
                xSemaphoreTake(s_lock, portMAX_DELAY);
                if (s_last_preview && s_last_preview_len > 0) {
                    uint8_t *copy = heap_caps_malloc(s_last_preview_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (copy) {
                        memcpy(copy, s_last_preview, s_last_preview_len);
                        free(s_pending_jpeg);
                        s_pending_jpeg = copy;
                        s_pending_jpeg_len = s_last_preview_len;
                    }
                    xSemaphoreGive(s_lock);
                    atomic_store(&s_frozen, true);
                    grove_uart_send_cmd(CMD_PREVIEW_OFF, 0);
                    muse_ui_camera_guide("青長押し: 写真を送信\n青1回: 撮り直し / 黄長押し: 閉じる");
                } else {
                    xSemaphoreGive(s_lock);
                    muse_ui_camera_guide("撮影タイムアウト\n青1回: 再撮影 / 黄長押し: 閉じる");
                }
            }
            continue;
        }

        if (type == PKT_STILL_JPEG && data && len > 0) {
            awaiting_still = false;
            save_pending_jpeg(data, len);
            preview_draw(data, len);
            free(data);
            atomic_store(&s_frozen, true);
            grove_uart_send_cmd(CMD_PREVIEW_OFF, 0);
            muse_ui_camera_guide("青長押し: 写真を送信\n青1回: 撮り直し / 黄長押し: 閉じる");
            ESP_LOGI(TAG, "still captured (%u B)", (unsigned)len);
        } else if (type == PKT_PREVIEW_JPEG && data && len > 0) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            free(s_last_preview);
            s_last_preview = data;
            s_last_preview_len = len;
            xSemaphoreGive(s_lock);

            if (!atomic_load(&s_frozen) && !awaiting_still) {
                preview_draw(data, len);
                preview_frames++;
                if (preview_frames == 1 || (preview_frames % 20) == 0) {
                    ESP_LOGI(TAG, "preview frame #%lu (%u B)", (unsigned long)preview_frames, (unsigned)len);
                }
            }
        } else {
            free(data);
        }
    }

cleanup:
    grove_camera_power_off();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    free(s_last_preview);
    s_last_preview = NULL;
    s_last_preview_len = 0;
    xSemaphoreGive(s_lock);

    muse_ui_camera_guide(NULL);
    muse_ui_image_hide();
    atomic_store(&s_frozen, false);
    atomic_store(&s_preview_active, false);
    atomic_store(&s_task_running, false);
    if (s_task_done) {
        xSemaphoreGive(s_task_done);
    }
    vTaskDeleteWithCaps(NULL);
}

bool stopwatch_camera_preview_active(void)
{
    return atomic_load(&s_preview_active);
}

void stopwatch_camera_preview_toggle(void)
{
    ensure_locks();
    if (atomic_load(&s_preview_active)) {
        stopwatch_camera_preview_close();
        return;
    }
    if (atomic_exchange(&s_busy, true)) {
        return;
    }
    atomic_store(&s_stop_req, false);
    atomic_store(&s_capture_req, false);
    atomic_store(&s_retake_req, false);
    atomic_store(&s_frozen, false);
    atomic_store(&s_preview_active, true);
    if (s_task_done) xSemaphoreTake(s_task_done, 0);

    if (xTaskCreateWithCaps(preview_task, "sw_cam", 8192, NULL, 4, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store(&s_preview_active, false);
        ESP_LOGE(TAG, "failed to create camera task");
    }
    atomic_store(&s_busy, false);
}

void stopwatch_camera_preview_close(void)
{
    ensure_locks();
    if (!atomic_load(&s_preview_active) && !atomic_load(&s_task_running)) {
        return;
    }
    atomic_store(&s_stop_req, true);
    if (atomic_load(&s_task_running) && s_task_done) {
        xSemaphoreTake(s_task_done, pdMS_TO_TICKS(1500));
    }
    atomic_store(&s_preview_active, false);
    muse_ui_camera_guide(NULL);
    muse_ui_image_hide();
}

void stopwatch_camera_shutter(void)
{
    if (!atomic_load(&s_preview_active)) return;
    if (atomic_load(&s_frozen)) {
        /* Second click while frozen: retake (resume live preview). */
        atomic_store(&s_retake_req, true);
    } else {
        atomic_store(&s_capture_req, true);
    }
}

bool stopwatch_camera_has_pending(void)
{
    ensure_locks();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool has = (s_pending_jpeg != NULL && s_pending_jpeg_len > 0);
    xSemaphoreGive(s_lock);
    return has;
}

bool stopwatch_camera_take_pending_base64(char **jpeg_base64, const char **error)
{
    if (!jpeg_base64 || !error) return false;
    *jpeg_base64 = NULL;
    *error = NULL;
    ensure_locks();

    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_pending_jpeg && s_pending_jpeg_len > 0) {
        *jpeg_base64 = to_base64(s_pending_jpeg, s_pending_jpeg_len);
        free(s_pending_jpeg);
        s_pending_jpeg = NULL;
        s_pending_jpeg_len = 0;
        xSemaphoreGive(s_lock);
        if (!*jpeg_base64) {
            *error = "camera memory allocation failed";
            return false;
        }
        return true;
    }
    if (atomic_load(&s_preview_active) && s_last_preview && s_last_preview_len > 0) {
        *jpeg_base64 = to_base64(s_last_preview, s_last_preview_len);
        xSemaphoreGive(s_lock);
        if (!*jpeg_base64) {
            *error = "camera memory allocation failed";
            return false;
        }
        return true;
    }
    xSemaphoreGive(s_lock);
    *error = "no photo captured";
    return false;
}

bool stopwatch_camera_capture(char **jpeg_base64, const char **error)
{
    if (!jpeg_base64 || !error) return false;
    *jpeg_base64 = NULL;
    *error = NULL;
    ensure_locks();

    if (atomic_load(&s_preview_active)) {
        return stopwatch_camera_take_pending_base64(jpeg_base64, error);
    }

    if (atomic_exchange(&s_busy, true)) {
        *error = "camera busy";
        return false;
    }
    atomic_store(&s_stop_req, false);

    bool ok = false;
    if (grove_camera_power_on() != ESP_OK) {
        *error = "grove power failed";
        goto done;
    }
    if (!wait_for_ready(4000)) {
        *error = "AtomS3R-CAM did not respond";
        goto power_off;
    }
    grove_uart_send_cmd(CMD_CAPTURE, 0);
    {
        int64_t deadline = esp_timer_get_time() + 4000000;
        while (esp_timer_get_time() < deadline) {
            uint8_t type = 0;
            uint8_t *data = NULL;
            size_t len = 0;
            if (!read_packet(&type, &data, &len, 500)) continue;
            if (type == PKT_STILL_JPEG && data && len > 0) {
                *jpeg_base64 = to_base64(data, len);
                free(data);
                ok = (*jpeg_base64 != NULL);
                if (!ok) *error = "camera memory allocation failed";
                break;
            }
            free(data);
            if (type == PKT_ERROR) {
                *error = "camera capture failed";
                break;
            }
        }
        if (!ok && !*error) {
            *error = "camera capture timeout";
        }
    }

power_off:
    grove_camera_power_off();
done:
    atomic_store(&s_busy, false);
    return ok;
}
