/*
 * M5Stack StopWatch external Grove UART camera (AtomS3R-CAM).
 * Powered via StopWatch M5PM1 5V boost (PMIC_PWR_5V_OUT) only while active.
 */

#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Implemented in board_m5stack_stopwatch.c: toggle M5PM1 Grove 5V boost. */
esp_err_t stopwatch_grove_power_set(bool on);

/* Toggle live camera preview on/off (left button long-press). */
void stopwatch_camera_preview_toggle(void);

/* Close live camera preview and cut Grove 5V power (keeps any saved photo). */
void stopwatch_camera_preview_close(void);

/* True while live camera preview is active or starting. */
bool stopwatch_camera_preview_active(void);

/* Trigger shutter capture during preview (right button single-click). */
void stopwatch_camera_shutter(void);

/* True if a captured photo is waiting to be attached to the next voice turn. */
bool stopwatch_camera_has_pending(void);

/* Consume pending photo (or current preview frame) as malloc'd base64 JPEG. */
bool stopwatch_camera_take_pending_base64(char **jpeg_base64, const char **error);

/* One-shot capture for camera.capture Home Link command. */
bool stopwatch_camera_capture(char **jpeg_base64, const char **error);

#ifdef __cplusplus
}
#endif
