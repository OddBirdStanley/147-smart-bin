#!/usr/bin/env bash
# Build and run the host tests for the pure-C parts of firmware/main.
# Hermetic: everything goes to a temporary directory that is removed on exit;
# no network, no ESP-IDF needed. Needs gcc; uses python3 (if present) only to
# check that the sample /api/status documents parse as JSON.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
main="$here/../main"
tmp="$(mktemp -d "${TMPDIR:-/tmp}/smartbin-host-test.XXXXXX")"
trap 'rm -rf "$tmp"' EXIT

cc="${CC:-gcc}"
cflags=(-std=c11 -O1 -g -Wall -Wextra -Werror -pedantic -Wformat=2 -Wshadow -I"$main")
srcs=("$here/test_host.c" "$main/mjpeg_fmt.c" "$main/status_json.c" "$main/fps_meter.c")

# Sanitizers when the toolchain has them.
san=(-fsanitize=address,undefined -fno-sanitize-recover=all)
if ! echo 'int main(void){return 0;}' | "$cc" "${san[@]}" -x c - -o "$tmp/probe" 2>/dev/null; then
    echo "note: sanitizers unavailable, building without them"
    san=()
fi

"$cc" "${cflags[@]}" "${san[@]}" "${srcs[@]}" -o "$tmp/test_host"
mkdir -p "$tmp/json"
"$tmp/test_host" "$tmp/json"

if command -v python3 >/dev/null 2>&1; then
    python3 -I -c '
import json, sys
for p in sys.argv[1:]:
    with open(p, "rb") as f:
        json.loads(f.read().decode("utf-8"))
print("%d sample JSON documents parse" % (len(sys.argv) - 1))
' "$tmp"/json/*.json
else
    echo "note: python3 not found, JSON documents not parsed"
fi
