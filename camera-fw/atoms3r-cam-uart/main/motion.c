#include "motion.h"
#include <math.h>
#include "esp_log.h"
#include <string.h>
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "bmi270_config.h"

static i2c_master_dev_handle_t imu;
static bool read_bytes(uint8_t reg, uint8_t *out, size_t len)
{
    return i2c_master_transmit_receive(imu, &reg, 1, out, len, 30) == ESP_OK;
}
static int get(uint8_t reg)
{
    uint8_t b;
    return read_bytes(reg, &b, 1) ? b : -1;
}
static bool put(uint8_t reg, uint8_t value)
{
    const uint8_t pair[] = {reg, value};
    return i2c_master_transmit(imu, pair, sizeof(pair), 30) == ESP_OK;
}

typedef struct {
    int64_t time;
    float dps2;
} sample_t;
static sample_t history[64];
static int next;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

static void poll_gyro(void *unused)
{
    (void)unused;
    for (;;) {
        int status = get(0x03);
        uint8_t v[6];
        if (status >= 0 && (status & 0x40) && read_bytes(0x12, v, sizeof v)) {
            float dps2 = 0;
            for (int i = 0; i < 6; i += 2) {
                int16_t raw = (int16_t)(v[i] | (v[i + 1] << 8));
                float speed = raw * (500.f / 32768.f);
                dps2 += speed * speed;
            }
            sample_t sample = {esp_timer_get_time(), dps2};
            portENTER_CRITICAL(&lock);
            history[next] = sample;
            next = (next + 1) % 64;
            portEXIT_CRITICAL(&lock);
        }
        vTaskDelay(pdMS_TO_TICKS(status < 0 ? 50 : 2));
    }
}

/* The center rows are exposed before they are clocked out. Use the RMS
 * rate across their integration window, with a margin for rolling readout. */
float motion_dps(int64_t middle_us, int exposure_us, int *samples)
{
    sample_t recent[64];
    portENTER_CRITICAL(&lock);
    memcpy(recent, history, sizeof recent);
    portEXIT_CRITICAL(&lock);
    int count = 0;
    float total = 0;
    int radius = exposure_us / 2 + 8000;
    for (int i = 0; i < 64; i++) {
        if (recent[i].time && recent[i].time >= middle_us - radius &&
            recent[i].time <= middle_us + radius) {
            total += recent[i].dps2;
            count++;
        }
    }
    *samples = count;
    return count >= 3 ? sqrtf(total / count) : -1.f;
}

bool motion_start(void)
{
    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t cfg = {.i2c_port = I2C_NUM_0,
                                         .scl_io_num = GPIO_NUM_0,
                                         .sda_io_num = GPIO_NUM_45,
                                         .clk_source = I2C_CLK_SRC_DEFAULT,
                                         .glitch_ignore_cnt = 7,
                                         .flags.enable_internal_pullup = true};
    if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) return false;
    int addr = i2c_master_probe(bus, 0x68, 30) == ESP_OK ? 0x68 : 0x69;
    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 400000};
    if (i2c_master_bus_add_device(bus, &dev, &imu) != ESP_OK || get(0) != 0x24) return false;
    /* Soft reset, disable advanced power saving, then load the config in 64-byte blocks. */
    if (!put(0x7e, 0xb6)) return false;
    vTaskDelay(pdMS_TO_TICKS(6));
    if (!put(0x7c, 0)) return false;
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!put(0x59, 0)) return false;
    _Static_assert(sizeof bmi270_config_file == 8192, "unexpected BMI270 configuration");
    for (size_t pos = 0; pos < sizeof bmi270_config_file; pos += 64) {
        uint8_t index[] = {0x5b, (pos >> 1) & 15, pos >> 5};
        uint8_t data[65] = {0x5e};
        memcpy(data + 1, bmi270_config_file + pos, 64);
        if (i2c_master_transmit(imu, index, sizeof index, 30) != ESP_OK ||
            i2c_master_transmit(imu, data, sizeof data, 30) != ESP_OK)
            return false;
    }
    if (!put(0x59, 1)) return false;
    vTaskDelay(pdMS_TO_TICKS(40));
    /* Require INIT_OK before enabling the gyro at 200 Hz, +/-500 dps. */
    if ((get(0x21) & 15) != 1 || !put(0x42, 0xe9) || !put(0x43, 2) || !put(0x7d, 2)) return false;
    vTaskDelay(pdMS_TO_TICKS(95));
    if (get(0x42) != 0xe9 || get(0x43) != 2 || get(0x7d) != 2) return false;
    if (xTaskCreatePinnedToCore(poll_gyro, "imu", 4096, NULL, 7, NULL, 1) != pdPASS) return false;
    ESP_LOGI("motion", "BMI270 ready at 0x%02x (200 Hz, +/-500 dps)", addr);
    return true;
}
