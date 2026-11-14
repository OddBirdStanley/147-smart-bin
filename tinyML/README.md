# Trash or recyclable tinyML classifier

Train a binary image classifier using ImageNet pretrained MobileNetV1 (0.25
width), then export a fully int8 TensorFlow Lite model. The model is designed
as a starting point for this repository's classic ESP32 (no PSRAM), but its
RAM use, inference speed, and accuracy still need to be measured on hardware.

## Dataset

Put JPEG or PNG images in these directories:

```text
dataset/
  train/recycable/  # Existing spelling; output label is "recyclable"
  train/trash/
  val/recycable/
  val/trash/
```

The current split has 27 recyclable and 21 trash training images, plus 4
recyclable and 5 trash validation images. Add diverse trash and recyclable
objects photographed with the bin camera and lighting. Keep shots of the same object/session in one split;
otherwise validation will overstate real performance. The present validation
set is too small to establish useful accuracy.

## Train and export

Use Python 3.11 and a virtual environment:

```sh
python3.11 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
.venv/bin/python train.py --check-data
KERAS_HOME=.keras .venv/bin/python train.py
```

The first training run downloads the ImageNet weights. `output/` receives
`trash_classifier.tflite` and `metadata.json`. The JSON records the exact
input/output quantization parameters, class order, validation confusion matrix,
and model size. A five-epoch trial produced a 306,952-byte model and classified
7 of 9 validation images correctly (2/4 recyclable, 5/5 trash). This is a
pipeline check, not a reliable accuracy estimate or an on-device result.

A 25-epoch comparison is in `output/epochs25/` and classified all 9 validation
images correctly (4/4 recyclable, 5/5 trash). The nine images are too few to
establish real-world accuracy; keep the original five-epoch model in `output/`
for comparison.

## ESP32 input and output contract

- Capture a frame, decode the JPEG, resize the **whole** image to 96×96 with
  bilinear interpolation, and use RGB channel order. Training uses the same
  whole-frame view. Do not crop or letterbox without retraining.
- Quantize each 0–255 RGB value with `round(pixel / scale + zero_point)`, clamp
  to `[-128, 127]`, and store it as `int8`. Read `scale` and `zero_point` from
  the generated metadata or the model tensor; do not assume fixed values.
- Dequantize the single int8 output as `(value - zero_point) * scale`.
  Values at least 0.5 mean **trash**; lower values mean **recyclable**.

## On the ESP32

The firmware runs this model once for each item its ultrasonic sensor detects
(the result goes out over MQTT), and for `POST /api/classify` in a build with
the HTTP server; the details are in `firmware/README.md` under "Classifier". In
short:

- The firmware embeds its own copy, `firmware/model/trash_classifier.tflite`,
  so retraining here changes nothing on the bin until you copy the new model
  over and rebuild:

  ```sh
  python3 firmware/model/update_model.py tinyML/output/epochs25/trash_classifier.tflite
  pio run -d firmware
  ```

  The script records the source path, size and SHA-256 in
  `firmware/model/model_info.h`, and the board checks the SHA-256 at boot.
  The copy now on the bin is `output/epochs25/` (306,952 bytes, SHA-256
  `440f054f…5bece19c9f`).
- The input path follows the contract above: the whole 320x240 frame is
  decoded, resized with TensorFlow's bilinear formula (half-pixel centres)
  and quantised as `train.py` does, in float32 with the same rounding. The
  firmware's host tests check this against the formula bit for bit. The
  JPEG decoder is a different one (TJpgDec, not libjpeg), so the pixels may
  differ slightly from training. That is not measured.
- Runtime: TensorFlow Lite Micro with Espressif's ESP-NN kernels (the ESP_TF
  library). The firmware registers exactly the model's ops: MUL, ADD,
  CONV_2D, DEPTHWISE_CONV_2D, MEAN, FULLY_CONNECTED, LOGISTIC. A retrained
  model with the same architecture needs no code change, only the two
  commands above. A different
  architecture may need other ops or a bigger tensor arena (constants in
  `firmware/src/classifier.cpp`).
- Memory, measured with a host build of the same runtime: a tensor arena
  of 73,728 bytes for the activations plus 30,720 bytes for the persistent
  part (TFLM reports 103,520 bytes in use). With the resize buffers that is 115,848 bytes of heap. The
  model and runtime add 400,344 bytes to the app image (on 2026-11-13; the
  `camera` build is 68 % of the 1,966,080-byte OTA slot in all). On the
  owner's board on 2026-11-11 that heap was not free next to WiFi and two
  stream viewers (`ESP_ERR_NO_MEM`); the defaults have changed since, and
  the fit is not measured yet.
- The nine validation images, decoded on the PC and run through the
  firmware's resize and a host build of the runtime, are all correct:
  - recyclable: 0.01953125, 0.1953125, 0.01171875, 0.04296875
  - trash: 0.8828125, 0.53125, 0.921875, 0.96875, 0.98046875

  These are host results, not on-device ones.

The [Keras MobileNet source](https://github.com/keras-team/keras/blob/master/keras/src/applications/mobilenet.py)
documents the 0.25 ImageNet checkpoint. The [TensorFlow transfer learning guide](https://www.tensorflow.org/tutorials/images/transfer_learning)
describes frozen feature extractors and MobileNet preprocessing; the
[TFLite quantization guide](https://ai.google.dev/edge/litert/models/post_training_integer_quant)
describes representative data and full integer export.
