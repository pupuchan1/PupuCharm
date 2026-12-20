#include "best_shot.h"
#include "motion.h"
#include "scoring.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "best_shot";

#define SLOTS 10
#define BYTES (320 * 240 * 2)
static uint8_t *frames, *scratch;
static metric_t metrics[SLOTS];
static SemaphoreHandle_t lock;
static unsigned sequence, session;
static bool active;
static int64_t enabled_us;
static int newest = -1;
static unsigned sent;
static bool gyro_ok;

void best_shot_enable(bool on)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (active != on) {
        ++session;
        active = on;
        enabled_us = esp_timer_get_time();
        newest = -1;
        memset(metrics, 0, sizeof metrics);
        if (!on) {
            memset(frames, 0, BYTES * SLOTS);
            memset(scratch, 0, BYTES);
        }
    }
    xSemaphoreGive(lock);
}

static void collect(void *unused)
{
    (void)unused;
    sensor_t *s = esp_camera_sensor_get();
    for (;;) {
        xSemaphoreTake(lock, portMAX_DELAY);
        bool run = active;
        unsigned epoch = session;
        int64_t since = enabled_us;
        xSemaphoreGive(lock);
        if (!run) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) continue;
        int64_t start = (int64_t)fb->timestamp.tv_sec * 1000000 + fb->timestamp.tv_usec;
        if (fb->len != BYTES || fb->format != PIXFORMAT_RGB565 || start < since ||
            esp_timer_get_time() - start > 180000) {
            esp_camera_fb_return(fb);
            continue;
        }
        int hi = s->get_reg(s, 3, 15), lo = s->get_reg(s, 4, 255);
        int exp = (hi < 0 || lo < 0) ? 48000 : ((hi << 8) | lo) * 100;
        if (exp < 100 || exp > 120000) exp = 48000;
        /* VSYNC is the start of readout. At 100 us/row, the center
         * of the 480-line array is read about 24 ms later. */
        metric_t m = {.center_us = start + 24000 - exp / 2, .exposure_us = exp, .dps = -1};
        if (gyro_ok) m.dps = motion_dps(m.center_us, exp, &m.samples);
        m.sharpness = definition(fb->buf);
        xSemaphoreTake(lock, portMAX_DELAY);
        if (active && epoch == session) {
            newest = (newest + 1) % SLOTS;
            memcpy(frames + newest * BYTES, fb->buf, BYTES);
            metrics[newest] = m;
            ++sequence;
        }
        xSemaphoreGive(lock);
        esp_camera_fb_return(fb);
    }
}

bool best_shot_init(void)
{
    /* Only GC0308 has the register layout and row timing used above.
     * Select page zero once. Leave automatic exposure and gain untouched. */
    sensor_t *s = esp_camera_sensor_get();
    if (!s || s->id.PID != GC0308_PID || s->set_reg(s, 0xfe, 255, 0)) return false;
    ESP_LOGI(TAG, "GC0308 auto exposure=%d gain16=%d", s->get_reg(s, 0xd2, 128) == 128,
             s->get_reg(s, 0x50, 63));
    lock = xSemaphoreCreateMutex();
    frames = heap_caps_malloc(BYTES * SLOTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    scratch = heap_caps_malloc(BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!lock || !frames || !scratch ||
        xTaskCreatePinnedToCore(collect, "recent", 6144, NULL, 4, NULL, 1) != pdPASS) {
        if (lock) vSemaphoreDelete(lock);
        free(frames);
        free(scratch);
        return false;
    }
    /* The collector stays inactive until the first call to best_shot_enable. */
    gyro_ok = motion_start();
    ESP_LOGI(TAG, "ready, gyro=%d", gyro_ok);
    return true;
}

bool best_shot_frame(bool still, camera_fb_t *frame)
{
    int64_t press = esp_timer_get_time();
    /* Allow readout of frames exposed up to 145 ms after the request. */
    if (still) vTaskDelay(pdMS_TO_TICKS(205));
    xSemaphoreTake(lock, portMAX_DELAY);
    int index = newest, count = 0, gyros = 0;
    if (still) {
        index = pick(metrics, SLOTS, press, &count, &gyros);
    } else if (sent == sequence) {
        index = -1;
    }
    metric_t winner = {0};
    if (index >= 0) {
        memcpy(scratch, frames + index * BYTES, BYTES);
        winner = metrics[index];
        if (!still) sent = sequence;
    }
    xSemaphoreGive(lock);
    if (index < 0) {
        if (!still) vTaskDelay(pdMS_TO_TICKS(3));
        return false;
    }
    if (still) {
        ESP_LOGI(TAG, "selected from %d frames (%d with gyro), offset %d ms, exposure %d us", count,
                 gyros, (int)((winner.center_us - press) / 1000), winner.exposure_us);
    }
    *frame = (camera_fb_t){
        .buf = scratch, .len = BYTES, .width = 320, .height = 240, .format = PIXFORMAT_RGB565};
    return true;
}
