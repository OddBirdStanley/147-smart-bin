#!/usr/bin/env python3
"""Host tests for the pure parts of the firmware.

Builds and runs the tests of src/se_proto.c (the secure-element packet layer
and its read-only whitelist), src/status_json.cpp (the /api/status and
POST /api/classify bodies) and src/bilinear.cpp (the classifier's resize)
with warnings as errors and, where the compiler can build and run them,
ASan/UBSan; then checks the JSON with Python's json module and the resize
against a Python reference of TensorFlow's bilinear formula. No board, no
PlatformIO, stdlib only.

    python3 firmware/test_host/run.py      (Windows: py firmware\\test_host\\run.py)

Compilers: $CC and $CXX if set, else gcc/g++, else clang/clang++. MSVC cl is
not supported; on Windows use MSYS2's UCRT64 gcc, or WSL.
"""
import argparse
import json
import math
import os
import random
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.normpath(os.path.join(HERE, "..", "src"))
EXE = ".exe" if sys.platform in ("win32", "cygwin", "msys") else ""

WARN = ["-Wall", "-Wextra", "-Werror"]
DEBUG = ["-g", "-O1"]
SAN = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]

NO_COMPILER = (
    "run.py: no {what} found (tried {tried}). Install gcc or clang, or set ${env}. "
    "On Windows: MSYS2's UCRT64 gcc (pacman -S mingw-w64-ucrt-x86_64-gcc, then put "
    "C:\\msys64\\ucrt64\\bin on PATH), or run the tests in WSL. MSVC cl is not supported."
)

PROBES = {
    "c": ("probe.c", "#include <stdlib.h>\n"
                     "int main(void) { char *p = malloc(4); p[0] = 1; int r = p[0] - 1; "
                     "free(p); return r; }\n"),
    "c++": ("probe.cpp", "#include <string>\n"
                         "int main() { std::string s(40, 'x'); return s[39] == 'x' ? 0 : 1; }\n"),
}

# status.jsonl: the guaranteed fields of docs/API.md, plus the documented extras.
WANT = {
    "device": {"name", "fw_version", "idf_version", "chip", "uptime_s", "free_heap",
               "min_free_heap", "largest_free_block"},
    "wifi": {"mode", "ssid", "ip", "rssi"},
    "camera": {"model", "ok", "error", "width", "height", "fps", "frames", "dropped",
               "last_frame_bytes", "frame_buf_bytes", "frame_buf_psram"},
    "stream": {"clients", "max_clients"},
}
SE_KEYS = {"enabled", "present", "i2c_addr", "revision", "serial", "config_locked",
           "data_locked", "variant"}
CLASSIFIER_KEYS = {"enabled", "ready", "error", "model_bytes", "arena_bytes",
                   "arena_used_bytes", "runs"}
# classify.jsonl: the 200 body of POST /api/classify.
CLASSIFY_WANT = {
    "frame": {"seq", "timestamp_us", "bytes", "width", "height"},
    "timing_ms": {"decode", "invoke", "total"},
}

# The resize cases: whole frames of these sizes to the model's 96x96, fed in
# the decoder's MCUs (16x8 for 4:2:2 JPEGs, 16x16 for 4:2:0), 100x75 being a
# size that is no multiple of either. (W, H, MCU_W, MCU_H, order, quantisation)
MODEL_QUANT = (1.0, -128)  # the model's input: q = v - 128
OTHER_QUANT = (0.9, -100)  # rounds off-grid and clamps at 127
BILINEAR_CASES = [(w, h, mw, mh, order, quant)
                  for w, h in ((320, 240), (640, 480), (100, 75))
                  for mw, mh, order, quant in ((16, 8, "raster", MODEL_QUANT),
                                               (16, 16, "raster", MODEL_QUANT),
                                               (16, 8, "shuffle", MODEL_QUANT),
                                               (16, 16, "raster", OTHER_QUANT))]


def say(*args):
    print(*args, flush=True)


def find_compiler(env, defaults, what):
    """The compiler command (a list) from $env, else the first of defaults on PATH."""
    value = os.environ.get(env, "").strip()
    if value:
        path = shutil.which(value)
        cmd = [path] if path else shlex.split(value)
        if not cmd or not shutil.which(cmd[0]):
            sys.exit("run.py: $%s is %r, which is not on PATH" % (env, value))
        cmd[0] = shutil.which(cmd[0])
    else:
        found = [shutil.which(name) for name in defaults]
        found = [p for p in found if p]
        if not found:
            sys.exit(NO_COMPILER.format(what=what, tried=", ".join(defaults), env=env))
        cmd = [found[0]]
    name = os.path.splitext(os.path.basename(cmd[0]))[0].lower()
    if name in ("cl", "clang-cl"):
        sys.exit("run.py: $%s is %s, which takes MSVC-style flags; MSVC is not "
                 "supported. Use gcc or clang (on Windows: MSYS2 UCRT64 gcc, or WSL)."
                 % (env, cmd[0]))
    return cmd


def first_line(text):
    for line in (text or "").splitlines():
        if line.strip():
            return line.strip()[:160]
    return ""


def sanitizer_problem(cmd, lang, tmp):
    """None if cmd builds and runs a tiny ASan/UBSan program, else why not."""
    name, code = PROBES[lang]
    src = os.path.join(tmp, name)
    exe = os.path.join(tmp, os.path.splitext(name)[0] + "_" + lang.replace("+", "x") + EXE)
    with open(src, "w", encoding="ascii", newline="\n") as f:
        f.write(code)
    try:
        r = subprocess.run(cmd + SAN + [src, "-o", exe], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
                           timeout=120)
        if r.returncode != 0:
            return "%s cannot build an ASan/UBSan program: %s" % (
                os.path.basename(cmd[0]), first_line(r.stdout))
        r = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           encoding="utf-8", errors="replace", timeout=60)
        if r.returncode != 0:
            return "an ASan/UBSan %s program built but exited with %d: %s" % (
                lang, r.returncode, first_line(r.stdout))
    except (OSError, subprocess.TimeoutExpired) as e:
        return "the ASan/UBSan %s probe failed: %s" % (lang, e)
    return None


def build(cmd, flags, sources, exe, tmp):
    r = subprocess.run(cmd + flags + sources + ["-o", exe], cwd=tmp)
    if r.returncode != 0:
        say("FAILED to build %s" % os.path.basename(exe))
    return r.returncode == 0


def run(exe, args, tmp):
    try:
        r = subprocess.run([exe] + args, cwd=tmp, timeout=600)
    except subprocess.TimeoutExpired:
        say("FAILED: %s timed out" % os.path.basename(exe))
        return False
    if r.returncode != 0:
        say("FAILED: %s exited with %d" % (os.path.basename(exe), r.returncode))
    return r.returncode == 0


def json_problems(d):
    problems = []
    if set(d) != set(WANT) | {"se", "classifier"}:
        problems.append("top-level keys %s" % sorted(d))
    for k, keys in WANT.items():
        if set(d.get(k, {})) != keys:
            problems.append("%s keys %s" % (k, sorted(d.get(k, {}))))
    se = d.get("se", {})
    if se != {"enabled": False} and set(se) != SE_KEYS:
        problems.append("se keys %s" % sorted(se))
    cls = d.get("classifier", {})
    if cls != {"enabled": False} and set(cls) != CLASSIFIER_KEYS:
        problems.append("classifier keys %s" % sorted(cls))
    if not isinstance(d["camera"]["fps"], float):
        problems.append("camera.fps is not a number with a decimal point")
    if d["wifi"]["mode"] not in ("sta", "ap"):
        problems.append("wifi.mode %r" % d["wifi"]["mode"])
    return problems


def classify_problems(d):
    problems = []
    if set(d) != {"label", "trash_probability", "threshold"} | set(CLASSIFY_WANT):
        problems.append("top-level keys %s" % sorted(d))
    for k, keys in CLASSIFY_WANT.items():
        if set(d.get(k, {})) != keys:
            problems.append("%s keys %s" % (k, sorted(d.get(k, {}))))
    p, t = d.get("trash_probability"), d.get("threshold")
    if not (isinstance(p, (int, float)) and 0 <= p <= 1 and isinstance(t, (int, float))):
        problems.append("trash_probability %r, threshold %r" % (p, t))
    elif d.get("label") != ("trash" if p >= t else "recyclable"):
        problems.append("label %r for %r against %r" % (d.get("label"), p, t))
    return problems


def check_jsonl(path, what, problems_of):
    """Parse each line of path with json and check it with problems_of."""
    docs = fails = 0
    with open(path, encoding="utf-8") as f:
        for line in f:
            docs += 1
            try:
                problems = problems_of(json.loads(line))
            except (ValueError, LookupError, TypeError, AttributeError) as e:
                problems = ["%s: %s" % (type(e).__name__, e)]
            for p in problems:
                print("%s line %d: %s" % (os.path.basename(path), docs, p), file=sys.stderr)
            fails += bool(problems)
    say("%s JSON checks: %d documents, %d failed" % (what, docs, fails))
    return fails == 0 and docs > 0


_F32 = struct.Struct("<f")


def f32(x):
    """x rounded to float32. Rounding each +, -, * or / of float32 values,
    computed in double, gives exactly float32 arithmetic's result."""
    return _F32.unpack(_F32.pack(x))[0]


def tf_bilinear(img, w, h, ow, oh, scale, zp):
    """img (w x h RGB bytes) resized as tf.image.resize(method="bilinear",
    antialias=False) does (half-pixel centres; TF's CPU ResizeBilinear kernel:
    HalfPixelScaler, compute_interpolation_weights, compute_lerp), then
    rint(v / scale + zp) clamped to int8, all in float32. Returns int8 bytes."""
    def axis(n_in, n_out):
        s = f32(n_in / n_out)
        out = []
        for i in range(n_out):
            src = f32(f32((i + 0.5) * s) - 0.5)
            lo = math.floor(src)
            out.append((max(lo, 0), min(math.ceil(src), n_in - 1), f32(src - lo)))
        return out

    scale = f32(scale)
    out = bytearray()
    xs = axis(w, ow)
    for ylo, yhi, fy in axis(h, oh):
        top, bot = ylo * w * 3, yhi * w * 3
        for xlo, xhi, fx in xs:
            for c in range(3):
                tl, tr = img[top + xlo * 3 + c], img[top + xhi * 3 + c]
                bl, br = img[bot + xlo * 3 + c], img[bot + xhi * 3 + c]
                t = f32(tl + f32((tr - tl) * fx))
                b = f32(bl + f32((br - bl) * fx))
                v = f32(t + f32((b - t) * fy))
                q = round(f32(f32(v / scale) + zp))  # round(): half to even, like rintf
                out.append(max(-128, min(127, q)) & 0xFF)
    return bytes(out)


def check_bilinear(exe, tmp):
    """Run each BILINEAR_CASES case through exe and compare byte for byte."""
    ow = oh = 96
    images, refs, fails = {}, {}, 0
    for w, h, mw, mh, order, (scale, zp) in BILINEAR_CASES:
        if (w, h) not in images:
            n = w * h * 3
            images[w, h] = random.Random(w * h).getrandbits(8 * n).to_bytes(n, "little")
            with open(os.path.join(tmp, "in_%dx%d.rgb" % (w, h)), "wb") as f:
                f.write(images[w, h])
        if (w, h, scale, zp) not in refs:
            refs[w, h, scale, zp] = tf_bilinear(images[w, h], w, h, ow, oh, scale, zp)
        name = "%dx%d in %dx%d MCUs, %s, scale %g, zero point %d" % (w, h, mw, mh, order, scale, zp)
        out = "out.bin"
        args = ["in_%dx%d.rgb" % (w, h), str(w), str(h), str(mw), str(mh), order, str(ow), str(oh),
                f32(scale).hex(), str(zp), out]
        if not run(exe, args, tmp):
            fails += 1
            continue
        with open(os.path.join(tmp, out), "rb") as f:
            got = f.read()
        want = refs[w, h, scale, zp]
        bad = [i for i in range(len(want)) if i >= len(got) or got[i] != want[i]]
        if bad or len(got) != len(want):
            i = bad[0] if bad else len(want)
            say("FAILED: bilinear %s: %d of %d values differ; first at row %d column %d channel %d"
                % (name, len(bad), len(want), i // (ow * 3), i // 3 % ow, i % 3))
            fails += 1
    say("bilinear checks: %d cases against the TF formula, %d failed" % (len(BILINEAR_CASES), fails))
    return fails == 0


def check_status_json(path):
    return check_jsonl(path, "status_json", json_problems)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-sanitizers", action="store_true",
                    help="build without ASan/UBSan even if the compiler supports them; "
                         "runs the path taken where they are not available (e.g. MinGW gcc)")
    a = ap.parse_args()

    cc = find_compiler("CC", ["gcc", "clang"], "C compiler")
    cxx = find_compiler("CXX", ["g++", "clang++"], "C++ compiler")
    say("compilers: %s, %s" % (" ".join(cc), " ".join(cxx)))

    tmp_kw = {"ignore_cleanup_errors": True} if sys.version_info >= (3, 10) else {}
    with tempfile.TemporaryDirectory(prefix="smartbin-host-", **tmp_kw) as tmp:
        if a.no_sanitizers:
            why = "--no-sanitizers given"
        else:
            why = sanitizer_problem(cc, "c", tmp) or sanitizer_problem(cxx, "c++", tmp)
        if why:
            say("sanitizers off (%s)" % why)
            san = []
        else:
            say("sanitizers on: ASan + UBSan")
            san = SAN

        failed = []

        # se_proto.c and bilinear.cpp include config.h for their switches. A
        # stub turns them on without pulling in include/config.h (and the WiFi
        # secrets it may include).
        with open(os.path.join(tmp, "config.h"), "w", encoding="ascii", newline="\n") as f:
            f.write("#define SMARTBIN_SE_ENABLE 1\n#define SMARTBIN_CLASSIFIER_ENABLE 1\n")

        exe = os.path.join(tmp, "test_se_proto" + EXE)
        if not (build(cc, ["-std=c99", "-pedantic"] + WARN + DEBUG + san + ["-I", tmp, "-I", SRC],
                      [os.path.join(HERE, "test_se_proto.c"), os.path.join(SRC, "se_proto.c")],
                      exe, tmp)
                and run(exe, [], tmp)):
            failed.append("se_proto")

        # The test writes one JSON document per line; the path is relative to
        # tmp so a non-ASCII temp path never goes through the C runtime's argv.
        exe = os.path.join(tmp, "test_status_json" + EXE)
        if not (build(cxx, ["-std=gnu++11"] + WARN + DEBUG + san + ["-I", SRC],
                      [os.path.join(HERE, "test_status_json.cpp"),
                       os.path.join(SRC, "status_json.cpp")],
                      exe, tmp)
                and run(exe, ["status.jsonl", "classify.jsonl"], tmp)):
            failed.append("status_json")
        else:
            if not check_status_json(os.path.join(tmp, "status.jsonl")):
                failed.append("status_json JSON")
            if not check_jsonl(os.path.join(tmp, "classify.jsonl"), "classify", classify_problems):
                failed.append("classify JSON")

        # -ffp-contract=off as in platformio.ini: a fused multiply-add (clang
        # makes them by default on arm64) would round differently from TF.
        exe = os.path.join(tmp, "test_bilinear" + EXE)
        if not (build(cxx, ["-std=gnu++11", "-ffp-contract=off"] + WARN + DEBUG + san
                      + ["-I", tmp, "-I", SRC],
                      [os.path.join(HERE, "test_bilinear.cpp"), os.path.join(SRC, "bilinear.cpp")],
                      exe, tmp)
                and run(exe, ["--selftest"], tmp)):
            failed.append("bilinear")
        elif not check_bilinear(exe, tmp):
            failed.append("bilinear TF formula")

    if failed:
        say("host tests: FAILED (%s)" % ", ".join(failed))
        return 1
    say("host tests: all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
