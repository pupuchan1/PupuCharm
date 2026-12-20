#pragma once

#include <stdbool.h>
#include "esp_camera.h"

bool best_shot_init(void);
void best_shot_enable(bool enabled);

/* Single consumer. The returned pixels remain valid until the next call or disable.
 * The caller must not return this buffer to esp_camera. */
bool best_shot_frame(bool still, camera_fb_t *frame);
