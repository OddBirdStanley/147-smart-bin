"""Train a compact MobileNet trash classifier and export full-int8 TFLite.

Run ``python train.py --check-data`` before installing TensorFlow to inspect the
dataset. The output class order is 0=recyclable, 1=trash.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys


ROOT = Path(__file__).resolve().parent
CLASSES = ("recycable", "trash")  # Keep the existing dataset directory spelling.
DISPLAY_CLASSES = ("recyclable", "trash")
IMAGE_SIZE = 96
ALPHA = 0.25
EXTENSIONS = {".jpg", ".jpeg", ".png"}


def check_data(root: Path) -> dict[str, dict[str, list[Path]]]:
    files: dict[str, dict[str, list[Path]]] = {}
    errors: list[str] = []
    hashes: dict[str, tuple[str, Path]] = {}
    for split in ("train", "val"):
        files[split] = {}
        for label in CLASSES:
            folder = root / split / label
            paths = sorted(p for p in folder.glob("*") if p.suffix.lower() in EXTENSIONS) if folder.is_dir() else []
            files[split][label] = paths
            print(f"{split}/{label}: {len(paths)} images")
            if not paths:
                errors.append(f"Add images to {folder}")
            for path in paths:
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                previous = hashes.get(digest)
                if previous and previous[0] != split:
                    errors.append(f"Identical image in train and val: {previous[1]} and {path}")
                hashes[digest] = (split, path)
    if errors:
        raise ValueError("Dataset is not ready:\n- " + "\n- ".join(errors))
    return files


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=ROOT / "dataset")
    parser.add_argument("--output", type=Path, default=ROOT / "output")
    parser.add_argument("--epochs", type=int, default=20)
    parser.add_argument("--batch-size", type=int, default=8)
    parser.add_argument("--check-data", action="store_true", help="Check folders without importing TensorFlow")
    args = parser.parse_args()
    try:
        files = check_data(args.data)
    except ValueError as exc:
        print(exc, file=sys.stderr)
        return 1
    if args.check_data:
        return 0
    if args.epochs < 1 or args.batch_size < 1:
        parser.error("--epochs and --batch-size must be positive")

    try:
        import numpy as np
        import tensorflow as tf
    except ImportError as exc:
        print(f"Missing training dependency: {exc}. Install requirements.txt in a Python 3.11 environment.", file=sys.stderr)
        return 1

    tf.keras.utils.set_random_seed(147)
    for split in files:
        for label in CLASSES:
            for path in files[split][label]:
                try:
                    tf.io.decode_image(path.read_bytes(), channels=3, expand_animations=False)
                except tf.errors.OpError as exc:
                    print(f"Unreadable image {path}: {exc}", file=sys.stderr)
                    return 1

    def load(split: str, shuffle: bool):
        return tf.keras.utils.image_dataset_from_directory(
            args.data / split,
            labels="inferred",
            class_names=list(CLASSES),
            label_mode="binary",
            image_size=(IMAGE_SIZE, IMAGE_SIZE),
            interpolation="bilinear",
            batch_size=args.batch_size,
            shuffle=shuffle,
            seed=147 if shuffle else None,
        )

    train_ds = load("train", True)
    val_ds = load("val", False)
    augment = tf.keras.Sequential([
        tf.keras.layers.RandomFlip("horizontal"),
        tf.keras.layers.RandomRotation(0.08),
        tf.keras.layers.RandomZoom(0.1),
    ])
    fit_ds = train_ds.map(
        lambda images, labels: (augment(images, training=True), labels),
        num_parallel_calls=tf.data.AUTOTUNE,
    ).prefetch(tf.data.AUTOTUNE)
    val_ds = val_ds.prefetch(tf.data.AUTOTUNE)

    # MobileNetV1 0.25 has ImageNet weights and a smaller model than the default
    # width. Rescaling lives in the graph so the exported model takes RGB pixels.
    base = tf.keras.applications.MobileNet(
        input_shape=(IMAGE_SIZE, IMAGE_SIZE, 3),
        alpha=ALPHA,
        include_top=False,
        weights="imagenet",
        pooling="avg",
    )
    base.trainable = False
    inputs = tf.keras.Input(shape=(IMAGE_SIZE, IMAGE_SIZE, 3), name="rgb_pixels")
    x = tf.keras.layers.Rescaling(1.0 / 127.5, offset=-1.0)(inputs)
    x = base(x, training=False)
    outputs = tf.keras.layers.Dense(1, activation="sigmoid", name="trash_probability")(x)
    model = tf.keras.Model(inputs, outputs)
    model.compile(optimizer=tf.keras.optimizers.Adam(1e-3), loss="binary_crossentropy", metrics=["accuracy"])
    model.fit(
        fit_ds,
        validation_data=val_ds,
        epochs=args.epochs,
        callbacks=[tf.keras.callbacks.EarlyStopping(monitor="val_loss", patience=5, restore_best_weights=True)],
    )

    def representative_data():
        # Calibrate from unaugmented training photos, never validation photos.
        for images, _ in train_ds.unbatch().batch(1).take(100):
            yield [tf.cast(images, tf.float32).numpy()]

    converter = tf.lite.TFLiteConverter.from_keras_model(model)
    converter.optimizations = [tf.lite.Optimize.DEFAULT]
    converter.representative_dataset = representative_data
    converter.target_spec.supported_ops = [tf.lite.OpsSet.TFLITE_BUILTINS_INT8]
    converter.inference_input_type = tf.int8
    converter.inference_output_type = tf.int8
    tflite = converter.convert()

    interpreter = tf.lite.Interpreter(model_content=tflite)
    interpreter.allocate_tensors()
    input_info = interpreter.get_input_details()[0]
    output_info = interpreter.get_output_details()[0]
    if input_info["dtype"] != np.int8 or output_info["dtype"] != np.int8:
        raise RuntimeError("Export did not produce full int8 input/output")
    if tuple(input_info["shape"]) != (1, IMAGE_SIZE, IMAGE_SIZE, 3) or tuple(output_info["shape"]) != (1, 1):
        raise RuntimeError("Export has an unexpected input or output shape")
    in_scale, in_zero = input_info["quantization"]
    out_scale, out_zero = output_info["quantization"]
    in_scale, in_zero = float(in_scale), int(in_zero)
    out_scale, out_zero = float(out_scale), int(out_zero)
    if in_scale <= 0 or out_scale <= 0:
        raise RuntimeError("Export has invalid quantization scales")

    correct = 0
    confusion = [[0, 0], [0, 0]]  # rows: actual; columns: predicted
    for images, labels in val_ds.unbatch().batch(1):
        pixels = images.numpy()
        quantized = np.clip(np.rint(pixels / in_scale + in_zero), -128, 127).astype(np.int8)
        interpreter.set_tensor(input_info["index"], quantized)
        interpreter.invoke()
        score = (int(interpreter.get_tensor(output_info["index"])[0, 0]) - out_zero) * out_scale
        actual = int(labels.numpy()[0, 0])
        predicted = int(score >= 0.5)
        confusion[actual][predicted] += 1
        correct += actual == predicted

    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "trash_classifier.tflite").write_bytes(tflite)
    metadata = {
        "model": "MobileNetV1 ImageNet transfer learning",
        "alpha": ALPHA,
        "input_size": [IMAGE_SIZE, IMAGE_SIZE],
        "input_color_order": "RGB",
        "resize": "bilinear to 96x96; resize entire frame",
        "input_dtype": "int8",
        "input_quantization": {"scale": in_scale, "zero_point": in_zero},
        "output_dtype": "int8",
        "output_quantization": {"scale": out_scale, "zero_point": out_zero},
        "output_meaning": "probability of trash after dequantization; >= 0.5 means trash",
        "classes": list(DISPLAY_CLASSES),
        "validation": {
            "count": sum(map(sum, confusion)),
            "accuracy": correct / sum(map(sum, confusion)),
            "confusion_matrix": confusion,
        },
        "model_bytes": len(tflite),
    }
    (args.output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n")
    print(json.dumps(metadata["validation"], indent=2))
    print(f"Saved {len(tflite):,} byte model to {args.output / 'trash_classifier.tflite'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
