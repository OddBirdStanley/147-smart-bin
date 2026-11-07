#!/usr/bin/env python3
"""Host tests for the pure parts of the firmware.

Builds and runs the tests of src/se_proto.c (the secure-element packet layer
and its read-only whitelist) and src/status_json.cpp (the /api/status body)
with warnings as errors and, where the compiler can build and run them,
ASan/UBSan; then checks the status JSON with Python's json module. No board,
no PlatformIO, stdlib only.

    python3 firmware/test_host/run.py      (Windows: py firmware\\test_host\\run.py)

Compilers: $CC and $CXX if set, else gcc/g++, else clang/clang++. MSVC cl is
not supported; on Windows use MSYS2's UCRT64 gcc, or WSL.
"""
import argparse
import json
import os
import shlex
import shutil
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
    if set(d) != set(WANT) | {"se"}:
        problems.append("top-level keys %s" % sorted(d))
    for k, keys in WANT.items():
        if set(d.get(k, {})) != keys:
            problems.append("%s keys %s" % (k, sorted(d.get(k, {}))))
    se = d.get("se", {})
    if se != {"enabled": False} and set(se) != SE_KEYS:
        problems.append("se keys %s" % sorted(se))
    if not isinstance(d["camera"]["fps"], float):
        problems.append("camera.fps is not a number with a decimal point")
    if d["wifi"]["mode"] not in ("sta", "ap"):
        problems.append("wifi.mode %r" % d["wifi"]["mode"])
    return problems


def check_status_json(path):
    """Parse each line of path with json and check the docs/API.md keys."""
    docs = fails = 0
    with open(path, encoding="utf-8") as f:
        for line in f:
            docs += 1
            try:
                problems = json_problems(json.loads(line))
            except (ValueError, LookupError, TypeError, AttributeError) as e:
                problems = ["%s: %s" % (type(e).__name__, e)]
            for p in problems:
                print("status.jsonl line %d: %s" % (docs, p), file=sys.stderr)
            fails += bool(problems)
    say("status_json JSON checks: %d documents, %d failed" % (docs, fails))
    return fails == 0 and docs > 0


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

        # se_proto.c includes config.h for SMARTBIN_SE_ENABLE. A stub turns it
        # on without pulling in include/config.h (and the WiFi secrets it may
        # include).
        with open(os.path.join(tmp, "config.h"), "w", encoding="ascii", newline="\n") as f:
            f.write("#define SMARTBIN_SE_ENABLE 1\n")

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
                and run(exe, ["status.jsonl"], tmp)):
            failed.append("status_json")
        elif not check_status_json(os.path.join(tmp, "status.jsonl")):
            failed.append("status_json JSON")

    if failed:
        say("host tests: FAILED (%s)" % ", ".join(failed))
        return 1
    say("host tests: all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
