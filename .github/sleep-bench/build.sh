#!/usr/bin/env bash
# Scratch (#157): the sleep bench images, USB-only, as the starter template builds them (production).
#
#   build.sh <sdk-checkout> <output-dir>
#
# TARGETS picks the chip targets (default: esp32s3 esp32c3 esp32c6 esp32). Needs Python 3 and PlatformIO 6.2.0.
set -euo pipefail
[ $# -eq 2 ] || { sed -n '4,6p' "$0" >&2; exit 2; }
sdk=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
read -r -a targets <<< "${TARGETS:-esp32s3 esp32c3 esp32c6 esp32}"
work=$(mktemp -d)
export PLATFORMIO_BUILD_CACHE_DIR="${PLATFORMIO_BUILD_CACHE_DIR:-$work/objects}"
mkdir -p "$PLATFORMIO_BUILD_CACHE_DIR"
git -C "$sdk" rev-parse HEAD > "$out/sdk-commit.txt"
cp "$here/README.md" "$out/"
for sketch in sleep-minute sleep-hour readme-example sleep-takeback; do
  for target in "${targets[@]}"; do
    project="$work/$sketch-$target"
    build="$project/.pio/build/$target"
    image="$out/$sketch-$target"
    python "$sdk/scripts/render_template.py" --output "$project" --sdk-path "$sdk" --board "$target" --environment production
    cp "$here/sketches/$sketch.cpp" "$project/src/main.cpp"
    pio run --project-dir "$project"
    python "$sdk/scripts/inspect_firmware_image.py" "$build" --chip "$target"
    mkdir -p "$image"
    cp "$build/firmware.bin" "$build/bootloader.bin" "$build/partitions.bin" "$here/sketches/$sketch.cpp" "$image/"
  done
done
ls -l "$out"/*/firmware.bin
