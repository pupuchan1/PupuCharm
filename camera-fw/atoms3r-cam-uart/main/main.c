#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "best_shot.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_camera.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "atoms3r_cam";

/* AtomS3R-CAM Grove HY2.0-4P pins (verified from M5Unified.inl):
 *   White (Ex_SDA) = GPIO 2 -> StopWatch RX (GPIO 10)
 *   Yellow (Ex_SCL) = GPIO 1 <- StopWatch TX (GPIO 11)
 */
#define GROVE_UART_PORT   UART_NUM_1
#define GROVE_UART_TX_PIN GPIO_NUM_2
#define GROVE_UART_RX_PIN GPIO_NUM_1
#define GROVE_UART_BAUD   921600

/* AtomS3R-CAM GC0308/OV3660 DVP pins */
#define CAM_PIN_POWER_EN  GPIO_NUM_18 /* Must be pulled LOW before camera init */
#define CAM_PIN_XCLK      21
#define CAM_PIN_SIOD      12
#define CAM_PIN_SIOC      9
#define CAM_PIN_D7        13
#define CAM_PIN_D6        11
#define CAM_PIN_D5        17
#define CAM_PIN_D4        4
#define CAM_PIN_D3        48
#define CAM_PIN_D2        46
#define CAM_PIN_D1        42
#define CAM_PIN_D0        3
#define CAM_PIN_VSYNC     10
#define CAM_PIN_HREF      14
#define CAM_PIN_PCLK      40

/* Wire protocol */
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

static uint8_t s_seq = 0;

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

static void uart_write_all(const uint8_t *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        int n = uart_write_bytes(GROVE_UART_PORT, (const char *)(data + off), len - off);
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        off += (size_t)n;
    }
}

static void send_packet(uint8_t type, const uint8_t *payload, uint32_t len)
{
    uint8_t hdr[10];
    uint16_t crc = len ? crc16_ccitt(payload, len) : 0xFFFF;
    hdr[0] = PROTO_MAGIC_0;
    hdr[1] = PROTO_MAGIC_1;
    hdr[2] = type;
    hdr[3] = s_seq++;
    hdr[4] = (uint8_t)(len & 0xFF);
    hdr[5] = (uint8_t)((len >> 8) & 0xFF);
    hdr[6] = (uint8_t)((len >> 16) & 0xFF);
    hdr[7] = (uint8_t)((len >> 24) & 0xFF);
    hdr[8] = (uint8_t)(crc & 0xFF);
    hdr[9] = (uint8_t)((crc >> 8) & 0xFF);

    uart_write_all(hdr, sizeof(hdr));
    if (len > 0 && payload) {
        uart_write_all(payload, len);
    }
}

static esp_err_t init_camera(void)
{
    /* Enable AtomS3R-CAM sensor power rail (active LOW) */
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CAM_PIN_POWER_EN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level(CAM_PIN_POWER_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(500));

    camera_config_t cfg = {
        .pin_pwdn = -1,
        .pin_reset = -1,
        .pin_xclk = CAM_PIN_XCLK,
        .pin_sccb_sda = CAM_PIN_SIOD,
        .pin_sccb_scl = CAM_PIN_SIOC,
        .pin_d7 = CAM_PIN_D7,
        .pin_d6 = CAM_PIN_D6,
        .pin_d5 = CAM_PIN_D5,
        .pin_d4 = CAM_PIN_D4,
        .pin_d3 = CAM_PIN_D3,
        .pin_d2 = CAM_PIN_D2,
        .pin_d1 = CAM_PIN_D1,
        .pin_d0 = CAM_PIN_D0,
        .pin_vsync = CAM_PIN_VSYNC,
        .pin_href = CAM_PIN_HREF,
        .pin_pclk = CAM_PIN_PCLK,
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_RGB565,
        .frame_size = FRAMESIZE_QVGA, /* 320x240: M5Stack official GC0308 default */
        .jpeg_quality = 12,
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
        .sccb_i2c_port = 0,
    };

    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_camera_init failed: %s (0x%x)", esp_err_to_name(err), (unsigned)err);
        return err;
    }

    sensor_t *s = esp_camera_sensor_get();
    if (s) {
        ESP_LOGI(TAG, "sensor PID=0x%04x", (unsigned)s->id.PID);
        s->set_vflip(s, 0);
        s->set_hmirror(s, 0);
    }

    camera_fb_t *fb = esp_camera_fb_get();
    if (fb) {
        ESP_LOGI(TAG, "warmup frame OK: %ux%u (%u B)",
                 (unsigned)fb->width, (unsigned)fb->height, (unsigned)fb->len);
        esp_camera_fb_return(fb);
    } else {
        ESP_LOGW(TAG, "warmup fb_get returned NULL");
    }
    ESP_LOGI(TAG, "camera ready");
    return ESP_OK;
}

static void send_frame_jpeg(uint8_t pkt_type, uint8_t quality, bool best_shot)
{
    camera_fb_t selected;
    camera_fb_t *fb;
    if (best_shot) {
        if (!best_shot_frame(pkt_type == PKT_STILL_JPEG, &selected)) {
            /* A preview may simply be waiting for the next frame. */
            if (pkt_type == PKT_STILL_JPEG) send_packet(PKT_ERROR, NULL, 0);
            return;
        }
        fb = &selected;
    } else {
        fb = esp_camera_fb_get();
    }
    if (!fb) {
        ESP_LOGW(TAG, "fb_get failed");
        send_packet(PKT_ERROR, NULL, 0);
        return;
    }

    uint8_t *jpg = NULL;
    size_t jpg_len = 0;
    bool ok = frame2jpg(fb, quality, &jpg, &jpg_len);
    if (!best_shot) esp_camera_fb_return(fb);

    if (!ok || !jpg || jpg_len < 4 || jpg[0] != 0xff || jpg[1] != 0xd8 ||
        jpg[jpg_len - 2] != 0xff || jpg[jpg_len - 1] != 0xd9) {
        ESP_LOGW(TAG, "frame2jpg failed");
        free(jpg);
        send_packet(PKT_ERROR, NULL, 0);
        return;
    }

    send_packet(pkt_type, jpg, (uint32_t)jpg_len);
    free(jpg);
}

static bool poll_command(uint8_t *cmd_out, uint8_t *arg_out, int timeout_ms)
{
    static int state = 0;
    static uint8_t cmd = 0;
    uint8_t b = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;

    while (true) {
        int remain_ms = (int)((deadline - esp_timer_get_time()) / 1000);
        if (remain_ms < 0) remain_ms = 0;
        int n = uart_read_bytes(GROVE_UART_PORT, &b, 1, pdMS_TO_TICKS(remain_ms));
        if (n <= 0) return false;

        switch (state) {
        case 0:
            if (b == PROTO_MAGIC_0) state = 1;
            break;
        case 1:
            if (b == PROTO_MAGIC_1) state = 2;
            else state = (b == PROTO_MAGIC_0) ? 1 : 0;
            break;
        case 2:
            cmd = b;
            state = 3;
            break;
        case 3:
            *cmd_out = cmd;
            *arg_out = b;
            state = 0;
            return true;
        }
    }
}

void app_main(void)
{
    const uart_config_t ucfg = {
        .baud_rate = GROVE_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(GROVE_UART_PORT, 1024, 4096, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(GROVE_UART_PORT, &ucfg));
    ESP_ERROR_CHECK(uart_set_pin(GROVE_UART_PORT, GROVE_UART_TX_PIN, GROVE_UART_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    bool cam_ok = (init_camera() == ESP_OK);
    bool best_shot = cam_ok && best_shot_init();
    if (cam_ok && !best_shot) ESP_LOGW(TAG, "using single-frame capture");
    bool preview = false;
    bool got_cmd = false;
    int64_t last_ready_us = 0;
    int64_t last_hb_us = 0;

    while (true) {
        int64_t now_hb = esp_timer_get_time();
        if (now_hb - last_hb_us >= 1000000) {
            last_hb_us = now_hb;
            ESP_LOGI(TAG, "hb cam_ok=%d preview=%d got_cmd=%d", cam_ok, preview, got_cmd);
        }
        uint8_t cmd = 0, arg = 0;
        if (poll_command(&cmd, &arg, preview ? 5 : 50)) {
            got_cmd = true;
            switch (cmd) {
            case CMD_PING:
                send_packet(cam_ok ? PKT_READY : PKT_ERROR, NULL, 0);
                break;
            case CMD_PREVIEW_ON:
                preview = cam_ok;
                if (best_shot) best_shot_enable(true);
                if (!cam_ok) send_packet(PKT_ERROR, NULL, 0);
                break;
            case CMD_PREVIEW_OFF:
                preview = false;
                if (best_shot) best_shot_enable(false);
                break;
            case CMD_CAPTURE:
                if (cam_ok) {
                    if (best_shot && !preview) best_shot_enable(true);
                    send_frame_jpeg(PKT_STILL_JPEG, 85, best_shot);
                    if (best_shot && !preview) best_shot_enable(false);
                } else {
                    send_packet(PKT_ERROR, NULL, 0);
                }
                break;
            default:
                break;
            }
            continue;
        }

        if (preview && cam_ok) {
            send_frame_jpeg(PKT_PREVIEW_JPEG, 55, best_shot);
        } else if (!got_cmd) {
            int64_t now = esp_timer_get_time();
            if (now - last_ready_us >= 250000) {
                last_ready_us = now;
                send_packet(cam_ok ? PKT_READY : PKT_ERROR, NULL, 0);
            }
        }
    }
}
