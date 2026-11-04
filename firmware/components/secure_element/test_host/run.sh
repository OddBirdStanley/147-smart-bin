#!/bin/sh
# Host tests for the secure_element component. Needs only gcc.
#
#   1. test_se_proto: the pure-C packet layer (se_proto.c).
#   2. test_se_glue:  secure_element.c built against idf_stubs/ and run
#      against a simulated ATECC608A, once per scenario, in three Kconfig
#      variants (auto-probe, fixed address, component disabled).
#
# Everything is built in a fresh temporary directory that is removed
# afterwards; the source tree is never written to. Set SE_TEST_VERBOSE=1
# to see the component's log lines.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
comp="$here/.."
out=$(mktemp -d "${TMPDIR:-/tmp}/se_host_test.XXXXXX")
trap 'rm -rf "$out"' EXIT INT TERM

cflags="-std=gnu99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"
if [ "${SE_TEST_VERBOSE:-0}" = 1 ]; then
    cflags="$cflags -DSE_TEST_VERBOSE"
fi

echo "test_se_proto"
# shellcheck disable=SC2086
gcc $cflags -pedantic -o "$out/test_se_proto" "$here/test_se_proto.c" "$comp/se_proto.c"
"$out/test_se_proto"

build_glue() { # name enable addr
    mkdir -p "$out/$1"
    {
        echo '#pragma once'
        echo '#define CONFIG_SMARTBIN_I2C_FREQ_HZ 100000'
        if [ "$2" = 1 ]; then
            echo '#define CONFIG_SMARTBIN_SE_ENABLE 1'
            echo "#define CONFIG_SMARTBIN_SE_I2C_ADDR $3"
        fi
    } > "$out/$1/sdkconfig.h"
    # shellcheck disable=SC2086
    gcc $cflags -I"$out/$1" -I"$here/idf_stubs" -I"$comp/include" \
        -I"$comp/../board/include" \
        -o "$out/$1/test_se_glue" \
        "$here/test_se_glue.c" "$comp/secure_element.c" "$comp/se_proto.c"
}

echo "test_se_glue (auto-probe)"
build_glue auto 1 0
for s in tngtls blank none junk awake_stale selftest nobus not608 slow_genkey; do
    "$out/auto/test_se_glue" "$s"
done

echo "test_se_glue (fixed address 53 = 0x35)"
build_glue fixed 1 53
for s in tngtls slow_genkey; do
    "$out/fixed/test_se_glue" "$s"
done

echo "test_se_glue (CONFIG_SMARTBIN_SE_ENABLE=n)"
build_glue off 0 0
"$out/off/test_se_glue" disabled

echo "all host tests passed"
