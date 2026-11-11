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
- The model weights are portable TFLite bytes, but the current firmware does
  not yet include a JPEG decoder or a TensorFlow Lite Micro runtime. Before
  adding inference to the camera task, measure the model's tensor arena and
  free heap with WiFi and the frame buffers active. The firmware has a
  1,966,080-byte OTA app slot, so also check the complete linked image size.

The [Keras MobileNet source](https://github.com/keras-team/keras/blob/master/keras/src/applications/mobilenet.py)
documents the 0.25 ImageNet checkpoint. The [TensorFlow transfer learning guide](https://www.tensorflow.org/tutorials/images/transfer_learning)
describes frozen feature extractors and MobileNet preprocessing; the
[TFLite quantization guide](https://ai.google.dev/edge/litert/models/post_training_integer_quant)
describes representative data and full integer export.
