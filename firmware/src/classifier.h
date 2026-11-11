/*
 * classifier.h - the trash/recyclable model on the bin (POST /api/classify).
 *
 * classifierStart() checks the embedded model and sets up TensorFlow Lite
 * Micro once at boot; classify() then runs one classification on the next
 * fresh camera frame. Both run on the loop() task only, so nothing here locks.
 * Built only with SMARTBIN_CLASSIFIER_ENABLE; the structs have no Arduino
 * dependency so status_json.cpp and test_host/ can use them.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

struct ClassifierStatus {
    bool enabled;              /* false -> "classifier": {"enabled": false} */
    bool ready;
    const char *error;         /* nullptr, or a short string such as "ESP_ERR_NO_MEM" */
    uint32_t model_bytes;
    uint32_t arena_bytes;      /* tensor arena allocated (both parts) */
    uint32_t arena_used_bytes; /* extra field: what TFLM reports in use */
    uint32_t runs;             /* classifications completed since boot */
};

struct ClassifyResult {
    bool trash;              /* trash_probability >= threshold */
    float trash_probability; /* the model's dequantised output, 0-1 */
    float threshold;
    uint32_t seq;            /* the frame classified */
    int64_t ts_us;
    uint32_t bytes;
    uint16_t width;
    uint16_t height;
    uint32_t decode_ms;      /* JPEG decode, resize and quantise */
    uint32_t invoke_ms;      /* the model alone */
    uint32_t total_ms;       /* from the request to the answer */
};

enum class ClassifyError { None, NotReady, CameraError, NoFrame, Failed };

/* Once, at the end of setup(). Logs one line: ready, or why not. */
void classifierStart();

ClassifierStatus classifierStatus();

/* Wait for a frame captured after this call, decode it, run the model.
 * start_us is when the request arrived (esp_timer time), for total_ms. */
ClassifyError classify(int64_t start_us, ClassifyResult &r);
