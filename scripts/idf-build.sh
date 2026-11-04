#!/usr/bin/env bash
# Build (and optionally flash + monitor) the smartbin firmware inside the
# official ESP-IDF container, pinned to one release.
#
#   scripts/idf-build.sh                        # idf.py build
#   scripts/idf-build.sh --target esp32s3       # set-target first (resets sdkconfig), then build
#   scripts/idf-build.sh --device /dev/ttyUSB0  # build, flash, monitor (Ctrl+] quits)
#   scripts/idf-build.sh -- menuconfig          # any idf.py arguments after --
#   scripts/idf-build.sh --dry-run ...          # print the container command only
#
# Needs podman or docker. The first build downloads espressif/mdns from the
# component registry, so it needs internet access.
#
# Status: written without a container runtime at hand; only --dry-run and
# the argument handling were exercised.
set -euo pipefail

IDF_TAG="v5.5.6"
IMAGE="docker.io/espressif/idf:${IDF_TAG}"

usage() {
    sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'
    cat <<EOF

Options:
  --target CHIP     esp32, esp32s3, esp32c3 ... (runs idf.py set-target CHIP first)
  --device DEV      serial port to flash and monitor, e.g. /dev/ttyUSB0
  --no-monitor      with --device: flash only
  --engine NAME     podman or docker (default: podman if installed, else docker)
  --dry-run         print the command instead of running it
  -h, --help        this help
  -- ARGS...        run "idf.py ARGS..." instead of the default actions

Image: ${IMAGE}
EOF
}

target=""
device=""
monitor=1
engine=""
dry_run=0
idf_args=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --target)     target="${2:?--target needs a chip name}"; shift 2 ;;
        --device)     device="${2:?--device needs a serial port}"; shift 2 ;;
        --no-monitor) monitor=0; shift ;;
        --engine)     engine="${2:?--engine needs podman or docker}"; shift 2 ;;
        --dry-run)    dry_run=1; shift ;;
        -h|--help)    usage; exit 0 ;;
        --)           shift; idf_args=("$@"); break ;;
        *)            echo "unknown option: $1 (see --help)" >&2; exit 2 ;;
    esac
done

if [[ -n "$target" && ! "$target" =~ ^esp32[a-z0-9]*$ ]]; then
    echo "--target: '$target' does not look like an ESP-IDF target (esp32, esp32s3, esp32c3 ...)" >&2
    exit 2
fi

if [[ -z "$engine" ]]; then
    if command -v podman >/dev/null 2>&1; then
        engine=podman
    elif command -v docker >/dev/null 2>&1; then
        engine=docker
    elif [[ $dry_run -eq 1 ]]; then
        engine=podman
    else
        echo "neither podman nor docker found; see firmware/README.md for a native build" >&2
        exit 1
    fi
fi
case "$engine" in
    podman|docker) ;;
    *) echo "--engine must be podman or docker" >&2; exit 2 ;;
esac

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
fw="$repo/firmware"
if [[ ! -f "$fw/CMakeLists.txt" ]]; then
    echo "firmware project not found at $fw" >&2
    exit 1
fi

# The idf.py command line run inside the container.
cmd=()
if [[ ${#idf_args[@]} -gt 0 ]]; then
    cmd=(idf.py "${idf_args[@]}")
else
    [[ -n "$target" ]] && cmd+=(idf.py set-target "$target" "&&")
    cmd+=(idf.py build)
    if [[ -n "$device" ]]; then
        cmd+=(flash)
        [[ $monitor -eq 1 ]] && cmd+=(monitor)
        cmd+=(-p "$device")
    fi
fi
# Join into one shell string; "&&" stays an operator, everything else is quoted.
script=""
for word in "${cmd[@]}"; do
    if [[ "$word" == "&&" ]]; then
        script+=" &&"
    else
        script+=" $(printf '%q' "$word")"
    fi
done
script="${script# }"

run=("$engine" run --rm)
if [[ -t 0 && -t 1 ]]; then
    run+=(-it)
fi
# Run as the calling user so build output stays owned by them.
if [[ "$engine" == podman ]]; then
    run+=(--userns=keep-id)
else
    run+=(--user "$(id -u):$(id -g)")
fi
run+=(-e HOME=/tmp -v "$fw:/project:z" -w /project)
if [[ -n "$device" ]]; then
    if [[ $dry_run -eq 0 && ! -e "$device" ]]; then
        echo "serial port $device does not exist" >&2
        exit 1
    fi
    run+=(--device "$device")
    if [[ "$engine" == podman ]]; then
        run+=(--group-add keep-groups)          # keeps dialout/uucp for the port
    elif [[ -e "$device" ]]; then
        run+=(--group-add "$(stat -c %g "$device")")
    fi
fi
run+=("$IMAGE" bash -c "$script")

if [[ $dry_run -eq 1 ]]; then
    printf '%q ' "${run[@]}"
    printf '\n'
    exit 0
fi
exec "${run[@]}"
