#pragma once
#include <stdbool.h>
#include <stdint.h>
bool motion_start(void);
float motion_dps(int64_t middle_us, int exposure_us, int *samples);
