#!/bin/sh
# Host tests for the pure-C packet layer (se_proto.c). Needs only gcc.
# Builds into a fresh temporary directory and removes it afterwards, so the
# source tree is never written to.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d "${TMPDIR:-/tmp}/se_proto_test.XXXXXX")
trap 'rm -rf "$out"' EXIT INT TERM

gcc -std=c99 -Wall -Wextra -Werror -pedantic -O1 -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -o "$out/test_se_proto" \
    "$here/test_se_proto.c" "$here/../se_proto.c"

"$out/test_se_proto"
