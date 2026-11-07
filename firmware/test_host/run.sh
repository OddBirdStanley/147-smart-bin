#!/bin/sh
# Host tests for the pure parts of the firmware: src/se_proto.c (the
# secure-element packet layer and its read-only whitelist) and
# src/status_json.cpp (the /api/status body). gcc/g++ with warnings as
# errors and ASan/UBSan; Python checks the JSON. No board, no PlatformIO.
#
#   firmware/test_host/run.sh
set -eu

here=$(cd "$(dirname "$0")" && pwd)
src="$here/../src"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

san="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g -O1"
warn="-Wall -Wextra -Werror"

# se_proto.c includes config.h for SMARTBIN_SE_ENABLE. A stub turns it on
# without pulling in include/config.h (and the WiFi secrets it may include).
printf '#define SMARTBIN_SE_ENABLE 1\n' > "$tmp/config.h"

gcc -std=c99 -pedantic $warn $san -I "$tmp" -I "$src" \
    "$here/test_se_proto.c" "$src/se_proto.c" -o "$tmp/test_se_proto"
"$tmp/test_se_proto"

g++ -std=gnu++11 $warn $san -I "$src" \
    "$here/test_status_json.cpp" "$src/status_json.cpp" -o "$tmp/test_status_json"
"$tmp/test_status_json" "$tmp/status.jsonl"

python=/usr/bin/python3
[ -x "$python" ] || python=python3
"$python" -I - "$tmp/status.jsonl" <<'EOF'
import json
import sys

# The guaranteed fields of docs/API.md, plus the documented extras.
want = {
    "device": {"name", "fw_version", "idf_version", "chip", "uptime_s", "free_heap",
               "min_free_heap", "largest_free_block"},
    "wifi": {"mode", "ssid", "ip", "rssi"},
    "camera": {"model", "ok", "error", "width", "height", "fps", "frames", "dropped",
               "last_frame_bytes", "frame_buf_bytes", "frame_buf_psram"},
    "stream": {"clients", "max_clients"},
}
se_keys = {"enabled", "present", "i2c_addr", "revision", "serial", "config_locked",
           "data_locked", "variant"}
docs = fails = 0
with open(sys.argv[1], encoding="utf-8") as f:
    for line in f:
        docs += 1
        d = json.loads(line)
        problems = []
        if set(d) != set(want) | {"se"}:
            problems.append("top-level keys %s" % sorted(d))
        for k, keys in want.items():
            if set(d.get(k, {})) != keys:
                problems.append("%s keys %s" % (k, sorted(d.get(k, {}))))
        se = d.get("se", {})
        if se != {"enabled": False} and set(se) != se_keys:
            problems.append("se keys %s" % sorted(se))
        if not isinstance(d["camera"]["fps"], float):
            problems.append("camera.fps is not a number with a decimal point")
        if d["wifi"]["mode"] not in ("sta", "ap"):
            problems.append("wifi.mode %r" % d["wifi"]["mode"])
        for p in problems:
            print("status.jsonl line %d: %s" % (docs, p), file=sys.stderr)
        fails += bool(problems)
print("status_json JSON checks: %d documents, %d failed" % (docs, fails))
sys.exit(1 if fails or docs == 0 else 0)
EOF
echo "host tests: all passed"
