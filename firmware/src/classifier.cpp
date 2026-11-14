/*
 * classifier.cpp - see classifier.h.
 *
 * TensorFlow Lite Micro and Espressif's ESP-NN kernels come from the ESP_TF
 * library (platformio.ini lib_deps). The JPEG is decoded by the core's
 * esp_jpg_decode() (esp32-camera's copy of ChaN's TJpgDec, linked from the
 * core's libesp32-camera.a) one MCU at a time, straight into the resize
 * (bilinear.cpp), which writes the int8 input tensor: no full-frame RGB
 * buffer exists. The frame is held only while it is decoded.
 *
 * Memory is taken once, at the end of setup(), after WiFi, MQTT's buffers,
 * mDNS and HTTP have taken theirs, and only if enough heap stays free
 * afterwards for what still allocates at runtime: the MQTT connection, WiFi,
 * and the stream viewers when HTTP is on (SMARTBIN_CLASSIFIER_HEAP_RESERVE in
 * config.h). Otherwise the classifier reports ESP_ERR_NO_MEM and the rest of
 * the bin runs as before. firmware/README.md ("Classifier") explains the
 * numbers.
 */
#include "classifier.h"

#include "config.h"

#if SMARTBIN_CLASSIFIER_ENABLE

#if !__has_include("tensorflow/lite/micro/micro_interpreter.h")
#error "SMARTBIN_CLASSIFIER_ENABLE needs the ESP_TF library: add lib_deps = nickjgniklu/ESP_TF@2.1.1 (see platformio.ini)"
#endif

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_jpg_decode.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <mbedtls/sha256.h>
#include <new>
#include <string.h>

#include "bilinear.h"
#include "frames.h"
#include "model_info.h"
#include "tensorflow/lite/micro/micro_allocator.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/schema/schema_generated.h"

/* The model, in flash (.rodata) and 16-byte aligned as TFLM wants it.
 * model_info.h changes with every swap (update_model.py), which rebuilds
 * this file and so re-reads the model. The path is relative to firmware/,
 * where PlatformIO runs the compiler. */
asm(".section .rodata.smartbin_model, \"a\"\n"
    ".balign 16\n"
    ".global smartbin_model\n"
    "smartbin_model:\n"
    ".incbin \"" SMARTBIN_MODEL_FILE "\"\n"
    ".global smartbin_model_end\n"
    "smartbin_model_end:\n"
    ".previous\n");
extern "C" const uint8_t smartbin_model[];
extern "C" const uint8_t smartbin_model_end[];

namespace {

/* Tensor arena for the current model, measured with a host build of the same
 * ESP_TF sources (firmware/README.md): the activations need exactly 73,728
 * bytes; the persistent part needed 29,796 bytes on the 64-bit host, which
 * should be an upper bound for the 32-bit ESP32. Both need re-measuring
 * after a model swap. Too little non-persistent arena fails cleanly; too
 * little persistent arena crashes inside TFLM, which the boot guard below
 * turns into "not ready" on the next boot. */
constexpr size_t kTempArenaBytes = 73728;
constexpr size_t kPersistentArenaBytes = 30 * 1024;
//constexpr size_t kTempArenaBytes = 70 * 1024; // for debugging memory only, above number was not enough when integrating mqtt connection to cloud.
//constexpr size_t kPersistentArenaBytes = 25 * 1024; // for debugging memory only, above number was not enough when integrating mqtt connection to cloud.

/* Heap that must stay free afterwards. config.h derives the default: 16 KiB
 * per stream viewer plus 16 KiB with HTTP on, 20 KiB for MQTT and WiFi with
 * HTTP off. */
constexpr size_t kHeapReserve = SMARTBIN_CLASSIFIER_HEAP_RESERVE;

/* "No fresh frame" after one capture timeout plus a little for publishing. */
constexpr uint32_t kFreshFrameTimeoutMs = SMARTBIN_CAPTURE_TIMEOUT_MS + 500;

constexpr float kThreshold = 0.5f;
constexpr uint32_t kCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t kStartingMagic = 0x434c5346; /* "CLSF" */

/* Survives a panic reset, so a crash while starting the classifier (a short
 * persistent arena, for example) does not become a boot loop. */
RTC_NOINIT_ATTR uint32_t s_starting;

ClassifierStatus s_status;
tflite::MicroMutableOpResolver<7> s_ops;
alignas(tflite::MicroInterpreter) uint8_t s_interpMem[sizeof(tflite::MicroInterpreter)];
tflite::MicroInterpreter *s_interp;
TfLiteTensor *s_input;
TfLiteTensor *s_output;
uint8_t *s_temp;       /* the two parts of the tensor arena */
uint8_t *s_persistent;
uint8_t *s_work;       /* bilinear.cpp's rows */
size_t s_workBytes;

struct Decode {
    const Frame *frame;
    Bilinear resize;
    bool started;
    uint16_t width;
    uint16_t height;
};

uint32_t msSince(int64_t us)
{
    return (uint32_t)((esp_timer_get_time() - us + 500) / 1000);
}

void logHeap(const char *what)
{
    Serial.printf("%sheap free %u, largest block %u, lowest so far %u", what,
                  (unsigned)heap_caps_get_free_size(kCaps), (unsigned)heap_caps_get_largest_free_block(kCaps),
                  (unsigned)heap_caps_get_minimum_free_size(kCaps));
}

/* Give all memory back; the interpreter is never used again. */
bool fail(const char *error, const char *why)
{
    heap_caps_free(s_work);
    heap_caps_free(s_temp);
    heap_caps_free(s_persistent);
    s_work = s_temp = s_persistent = nullptr;
    s_status.arena_bytes = s_status.arena_used_bytes = 0;
    s_status.error = error;
    Serial.printf("classifier: not ready: %s: %s; ", error, why);
    logHeap("");
    Serial.println();
    return false;
}

size_t readJpeg(void *arg, size_t index, uint8_t *buf, size_t len)
{
    const Frame &f = *((Decode *)arg)->frame;
    if (index >= f.len) {
        return 0;
    }
    len = len < f.len - index ? len : f.len - index;
    if (buf != nullptr) {
        memcpy(buf, f.data + index, len);
    }
    return len;
}

/* esp_jpg_decode() calls this once with no data and the frame size before
 * the first MCU, once per MCU, and once with no data at the end. */
bool writeRgb(void *arg, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t *data)
{
    Decode &d = *(Decode *)arg;
    if (data == nullptr) {
        if (x == 0 && y == 0) {
            d.width = w;
            d.height = h;
            d.started = bilinearBegin(d.resize, s_work, s_workBytes, w, h, s_input->dims->data[2],
                                      s_input->dims->data[1], s_input->params.scale,
                                      s_input->params.zero_point, s_input->data.int8);
        }
        return true;
    }
    return d.started && bilinearBlock(d.resize, x, y, w, h, data);
}

bool modelMatches()
{
    uint8_t sum[32];
    if (mbedtls_sha256_ret(smartbin_model, s_status.model_bytes, sum, 0) != 0) {
        return false;
    }
    char hex[65];
    for (int i = 0; i < 32; i++) {
        snprintf(hex + 2 * i, 3, "%02x", sum[i]);
    }
    return s_status.model_bytes == SMARTBIN_MODEL_BYTES && strcmp(hex, SMARTBIN_MODEL_SHA256) == 0;
}

bool start()
{
    if (!modelMatches()) {
        return fail("ESP_ERR_INVALID_CRC", "the embedded model does not match model/model_info.h "
                                           "(run model/update_model.py and rebuild)");
    }
    const tflite::Model *model = tflite::GetModel(smartbin_model);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        return fail("ESP_ERR_INVALID_VERSION", "the model's schema version is not the one TFLM supports");
    }
    /* The model's ops (MobileNetV1 with a rescaling front and a sigmoid head). */
    if (s_ops.AddMul() != kTfLiteOk || s_ops.AddAdd() != kTfLiteOk || s_ops.AddConv2D() != kTfLiteOk ||
        s_ops.AddDepthwiseConv2D() != kTfLiteOk || s_ops.AddMean() != kTfLiteOk ||
        s_ops.AddFullyConnected() != kTfLiteOk || s_ops.AddLogistic() != kTfLiteOk) {
        return fail("ESP_FAIL", "cannot register the ops");
    }

    Serial.printf("Before tensor allocation: free=%u largest=%u\n",
        (unsigned)heap_caps_get_free_size(kCaps),
        (unsigned)heap_caps_get_largest_free_block(kCaps)); // for debugging memory only

    s_temp = (uint8_t *)heap_caps_aligned_alloc(16, kTempArenaBytes, kCaps);

    Serial.printf("Temp arena: %s\n",
        s_temp ? "OK" : "FAILED"); // for debugging memory only

    s_persistent = (uint8_t *)heap_caps_aligned_alloc(16, kPersistentArenaBytes, kCaps);

    Serial.printf("Persistent arena: %s\n",
        s_persistent ? "OK" : "FAILED"); // for debugging memory only

    if (s_temp == nullptr || s_persistent == nullptr) {
        return fail("ESP_ERR_NO_MEM", "cannot allocate the tensor arena");
    }
    s_status.arena_bytes = kTempArenaBytes + kPersistentArenaBytes;
    tflite::MicroAllocator *alloc =
        tflite::MicroAllocator::Create(s_persistent, kPersistentArenaBytes, s_temp, kTempArenaBytes);
    if (alloc == nullptr) {
        return fail("ESP_FAIL", "cannot set up the tensor arena");
    }
    s_interp = new (s_interpMem) tflite::MicroInterpreter(model, s_ops, alloc);
    if (s_interp->AllocateTensors() != kTfLiteOk) {
        return fail("ESP_FAIL", "AllocateTensors failed (TFLM's message is above)");
    }
    s_status.arena_used_bytes = s_interp->arena_used_bytes();

    s_input = s_interp->input(0);
    s_output = s_interp->output(0);
    const TfLiteIntArray *in = s_input->dims;
    if (s_input->type != kTfLiteInt8 || in->size != 4 || in->data[0] != 1 || in->data[3] != 3 ||
        !(s_input->params.scale > 0.0f) || s_output->type != kTfLiteInt8 || s_output->bytes != 1 ||
        !(s_output->params.scale > 0.0f)) {
        return fail("ESP_ERR_NOT_SUPPORTED", "the model is not int8 1xHxWx3 in, one int8 value out");
    }
    s_workBytes = bilinearWorkBytes(in->data[2], in->data[1]);
    s_work = (uint8_t *)heap_caps_malloc(s_workBytes, kCaps);
    if (s_work == nullptr) {
        return fail("ESP_ERR_NO_MEM", "cannot allocate the resize rows");
    }

    /* for debugging memory only */
    Serial.println("\n=== HEAP AFTER ALL CLASSIFIER ALLOCATIONS ===");

    Serial.printf("Free: %u\n",
        (unsigned)heap_caps_get_free_size(kCaps));

    Serial.printf("Largest: %u\n",
        (unsigned)heap_caps_get_largest_free_block(kCaps));

    Serial.printf("Reserve required: %u (SMARTBIN_CLASSIFIER_HEAP_RESERVE, %s)\n",
        (unsigned)kHeapReserve, SMARTBIN_HTTP_ENABLE ? "stream viewers, MQTT and WiFi" : "MQTT and WiFi");

    Serial.println("============================================");

    if (heap_caps_get_free_size(kCaps) < kHeapReserve) {
        char why[128];

        snprintf(
            why,
            sizeof(why),
            "free heap would be below the %u-byte runtime reserve (SMARTBIN_CLASSIFIER_HEAP_RESERVE)",
            (unsigned)kHeapReserve
        );

        return fail("ESP_ERR_NO_MEM", why);
    }
    return true;
}

} // namespace

void classifierStart()
{
    s_status.enabled = true;
    s_status.model_bytes = (uint32_t)(smartbin_model_end - smartbin_model);
    const esp_reset_reason_t reset = esp_reset_reason();
    const bool crashed = reset == ESP_RST_PANIC || reset == ESP_RST_INT_WDT || reset == ESP_RST_TASK_WDT ||
                         reset == ESP_RST_WDT;
    if (crashed && s_starting == kStartingMagic) {
        s_starting = 0; /* try again after the next reset */
        fail("ESP_ERR_INVALID_STATE", "the last boot crashed while starting the classifier");
        return;
    }
    s_starting = kStartingMagic;
    const int64_t t0 = esp_timer_get_time();

    /* for debugging memory only */
    Serial.println("\n===== CLASSIFIER STARTUP DIAGNOSTICS =====");

    Serial.printf("Model size: %u bytes\n",
        (unsigned)s_status.model_bytes);

    Serial.printf("Free internal heap: %u bytes\n",
        (unsigned)heap_caps_get_free_size(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    Serial.printf("Largest free block: %u bytes\n",
        (unsigned)heap_caps_get_largest_free_block(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    Serial.printf("Temporary arena required: %u bytes\n",
        (unsigned)kTempArenaBytes);

    Serial.printf("Persistent arena required: %u bytes\n",
        (unsigned)kPersistentArenaBytes);

    Serial.println("==========================================");

    s_status.ready = start();
    s_starting = 0;
    if (!s_status.ready) {
        return;
    }
    Serial.printf("classifier: ready in %u ms: model %u bytes (%.12s..., from %s), input %dx%dx3 int8 "
                  "(scale %g, zero point %d), arena %u bytes, %u used; ",
                  (unsigned)msSince(t0), (unsigned)s_status.model_bytes, SMARTBIN_MODEL_SHA256,
                  SMARTBIN_MODEL_SOURCE, s_input->dims->data[2], s_input->dims->data[1],
                  (double)s_input->params.scale, (int)s_input->params.zero_point,
                  (unsigned)s_status.arena_bytes, (unsigned)s_status.arena_used_bytes);
    logHeap("");
    Serial.println();
}

ClassifierStatus classifierStatus()
{
    return s_status;
}

ClassifyError classify(int64_t start_us, ClassifyResult &r)
{
    if (!s_status.ready) {
        return ClassifyError::NotReady;
    }
    if (cameraInError()) {
        return ClassifyError::CameraError;
    }
    Frame f;
    if (!frameWait(frameLatestSeq(), kFreshFrameTimeoutMs, f)) {
        return cameraInError() ? ClassifyError::CameraError : ClassifyError::NoFrame;
    }
    const int64_t t_decode = esp_timer_get_time();
    Decode d = {};
    d.frame = &f;
    const esp_err_t err = esp_jpg_decode(f.len, JPG_SCALE_NONE, readJpeg, writeRgb, &d);
    const bool decoded = err == ESP_OK && d.started && bilinearDone(d.resize);
    r = ClassifyResult{};
    r.seq = f.seq;
    r.ts_us = f.ts_us;
    r.bytes = (uint32_t)f.len;
    r.width = d.width;
    r.height = d.height;
    frameRelease(f); /* the camera may reuse the buffer while the model runs */
    r.decode_ms = msSince(t_decode);
    if (!decoded) {
        Serial.printf("classify: frame %lu (%u bytes): JPEG decode failed (%s)\n", (unsigned long)r.seq,
                      (unsigned)r.bytes, err != ESP_OK ? esp_err_to_name(err) : "unexpected MCU order or size");
        return ClassifyError::Failed;
    }

    const int64_t t_invoke = esp_timer_get_time();
    const TfLiteStatus st = s_interp->Invoke();
    r.invoke_ms = msSince(t_invoke);
    if (st != kTfLiteOk) {
        Serial.printf("classify: frame %lu: Invoke failed after %u ms\n", (unsigned long)r.seq,
                      (unsigned)r.invoke_ms);
        return ClassifyError::Failed;
    }
    const int q = s_output->data.int8[0];
    float p = (float)(q - s_output->params.zero_point) * s_output->params.scale;
    p = p < 0.0f ? 0.0f : p > 1.0f ? 1.0f : p;
    r.trash_probability = p;
    r.threshold = kThreshold;
    r.trash = p >= kThreshold;
    s_status.runs++;
    r.total_ms = msSince(start_us);
    Serial.printf("classify: %s %.4f (q %d) frame %lu %ux%u %u bytes; decode %u ms, invoke %u ms, total %u ms; "
                  "loop stack %u bytes never used; ",
                  r.trash ? "trash" : "recyclable", (double)p, q, (unsigned long)r.seq, (unsigned)r.width,
                  (unsigned)r.height, (unsigned)r.bytes, (unsigned)r.decode_ms, (unsigned)r.invoke_ms,
                  (unsigned)r.total_ms, (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    logHeap("");
    Serial.println();
    return ClassifyError::None;
}

#endif /* SMARTBIN_CLASSIFIER_ENABLE */
