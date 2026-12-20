#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <math.h>

static inline int luma(const uint8_t *p)
{
    int g = ((p[0] & 7) << 5) | ((p[1] & 224) >> 3);
    return ((p[0] & 248) * 77 + g * 150 + ((p[1] & 31) << 3) * 29) >> 8;
}

/* Prefer clean edges, suppress low contrast sensor noise and weight
 * the center of the round view. Pixels are big-endian RGB565. */
static float definition(const uint8_t *rgb)
{
    uint32_t sum = 0;
    for (int y = 20; y < 220; y += 2) {
        for (int x = 60; x < 260; x += 2) {
            int dx = x - 160, dy = y - 120;
            int r2 = dx * dx + dy * dy;
            if (r2 > 10000) continue;
            const uint8_t *p = rgb + 2 * (y * 320 + x);
            int h = abs(luma(p + 2) - luma(p - 2));
            int v = abs(luma(p + 640) - luma(p - 640));
            int g = (h > v ? h : v) - 12;
            if (g <= 0) continue;
            if (g > 100) g = 100;
            sum += g * g * (r2 < 3600 ? 2 : 1);
        }
    }
    return sum / 10000.f;
}

typedef struct {
    int64_t center_us;
    int exposure_us, samples;
    float sharpness, dps;
} metric_t;

static inline bool eligible_frame(const metric_t *frame, int64_t press)
{
    int64_t dt = frame->center_us - press;
    return frame->center_us && dt >= -185000 && dt <= 145000;
}

static int pick(const metric_t *m, int n, int64_t press, int *eligible, int *with_gyro)
{
    *eligible = 0;
    *with_gyro = 0;
    float max_sharp = 1.f;
    for (int i = 0; i < n; i++) {
        if (!eligible_frame(&m[i], press)) continue;
        ++*eligible;
        if (m[i].dps >= 0.f) ++*with_gyro;
        if (m[i].sharpness > max_sharp) max_sharp = m[i].sharpness;
    }
    int best = -1;
    float best_score = -1e6f;
    for (int i = 0; i < n; i++) {
        int64_t dt = m[i].center_us - press;
        if (!eligible_frame(&m[i], press)) continue;
        /* Allow slightly softer images if the gyro predicts less smear.
         * If IMU data is missing, compare on image content and timing. */
        float angle = fmaxf(0.f, m[i].dps - 0.6f) * m[i].exposure_us / 1000000.f;
        float stable = *with_gyro == *eligible ? 1.f / (1.f + angle * 5.f) : 0.f;
        float score = .63f * m[i].sharpness / max_sharp + .30f * stable - .07f * llabs(dt) / 185000.f;
        if (score > best_score) {
            best_score = score;
            best = i;
        }
    }
    return best;
}
