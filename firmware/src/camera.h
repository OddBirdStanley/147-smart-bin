/*
 * camera.h - the one camera. arducam.cpp implements it for the Arducam Mini
 * 2MP Plus; with SMARTBIN_TESTPATTERN, testpattern.cpp does instead.
 *
 * Only the capture task in frames.cpp calls these (the camera FIFO is
 * single-reader), so nothing here locks.
 */
#pragma once

#include <esp_err.h>
#include <stddef.h>
#include <stdint.h>

extern const char *const kCameraModel;

/* Probe and set up the camera; call again after a failure to retry.
 * ESP_ERR_NOT_FOUND when it does not answer. */
esp_err_t cameraInit();

/*
 * Capture one JPEG into buf (capacity cap, a multiple of 4). On success *len
 * bytes start with FF D8 and end with FF D9. ESP_ERR_INVALID_SIZE: the frame
 * did not fit. ESP_ERR_TIMEOUT: the camera never finished.
 * ESP_ERR_INVALID_RESPONSE: not a whole JPEG. Each of these drops one frame.
 */
esp_err_t cameraCapture(uint8_t *buf, size_t cap, size_t *len);
