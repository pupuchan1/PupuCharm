#include <assert.h>
#include <stdio.h>
#include "../main/scoring.h"
static uint8_t frame[320 * 240 * 2];
static float pattern(int blur)
{
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++) {
            int total = 0;
            for (int i = -blur; i <= blur; i++)
                total += ((x + i + 32) / 16) % 2 ? 210 : 35;
            int l = total / (blur * 2 + 1);
            int v = ((l >> 3) << 11) | ((l >> 2) << 5) | (l >> 3);
            frame[(y * 320 + x) * 2] = v >> 8;
            frame[(y * 320 + x) * 2 + 1] = v;
        }
    return definition(frame);
}
int main(void)
{
    const int t = 1000000;
    int n, g;
    float flat = definition(frame), sharp = pattern(0), soft = pattern(5);
    assert(sharp > soft && soft > flat && flat == 0);
    metric_t m[] = {{t - 50000, 48000, 10, sharp, 1},       {t, 48000, 10, soft, 20},
                    {t + 50000, 48000, 10, sharp, 12},      {t - 300000, 48000, 10, sharp * 10, 0},
                    {t + 200000, 48000, 10, sharp * 10, 0}, {0}};
    assert(pick(m, 6, t, &n, &g) == 0 && n == 3 && g == 3);
    m[0].dps = 18;
    m[2].dps = 0.3;
    assert(pick(m, 6, t, &n, &g) == 2);
    m[1].sharpness = sharp;
    m[1].dps = .3;
    assert(pick(m, 6, t, &n, &g) == 1);
    m[0].dps = -1;
    m[1].sharpness = soft;
    m[2].sharpness = soft;
    assert(pick(m, 6, t, &n, &g) == 0 && g == 2);
    assert(pick(m, 6, 3000000, &n, &g) == -1 && n == 0);
    metric_t boundary[] = {{.center_us = t - 185000}, {.center_us = t + 145000}};
    assert(pick(boundary, 2, t, &n, &g) == 1 && n == 2);
    boundary[0].center_us--;
    boundary[1].center_us++;
    assert(pick(boundary, 2, t, &n, &g) == -1 && n == 0);
    printf("OK: sharp=%.2f soft=%.2f flat=%.2f; pre, post, timing, stale frames, gyro fallback\n", sharp,
           soft, flat);
}
