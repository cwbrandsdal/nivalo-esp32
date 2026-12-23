#!/usr/bin/env bash
# TEMPORARY (#144): the updates-on-trial bench images, in the order of the bench run (README.md here).
#
#   build.sh <sdk-checkout> <output-dir> [<product-id> <first-security-version>]
#
# Without a product: USB-only images (what the branch's workflow builds). With one: each image is a release of that
# product, image n with security version first + n - 1. TARGETS picks the chip targets (default: esp32s3).
# Needs Python 3 and PlatformIO 6.2.0.
set -euo pipefail
[ $# -eq 2 ] || [ $# -eq 4 ] || { sed -n '4,8p' "$0" >&2; exit 2; }
sdk=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
product=${3:-}
first=${4:-}
if [ -n "$product" ] && ! [[ "$first" =~ ^[1-9][0-9]{0,8}$ ]]; then
  echo "the first security version must be a positive number" >&2
  exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
read -r -a targets <<< "${TARGETS:-esp32s3}"
# Each image's name, then its sketch: a sketch runs more than once in the run.
order=(first-check-no:check-no fine:fine check-yes:check-yes check-no:check-no no-network:no-network
       crash-setup:crash-setup hang-loop:hang-loop hang-setup:hang-setup power-cut-trial:power-cut-trial
       power-cut-kept:power-cut-kept other-slot-check-no:check-no power-cut-first-start:fine)
work=$(mktemp -d)
export PLATFORMIO_BUILD_CACHE_DIR="${PLATFORMIO_BUILD_CACHE_DIR:-$work/objects}"
mkdir -p "$PLATFORMIO_BUILD_CACHE_DIR"
git -C "$sdk" rev-parse HEAD > "$out/sdk-commit.txt"
cp "$here/README.md" "$out/"
index=0
for entry in "${order[@]}"; do
  name=${entry%%:*}
  sketch=${entry#*:}
  index=$((index + 1))
  number=$(printf '%02d' "$index")
  identity=()
  label="USB only"
  if [ -n "$product" ]; then
    version=$((first + index - 1))
    identity=(--product-id "$product" --security-version "$version")
    label="security version $version, version label bench-$number-$name"
  fi
  for target in "${targets[@]}"; do
    # One render per board: a product's release is one firmware identity per board.
    project="$work/$name-$target"
    build="$project/.pio/build/$target"
    image="$out/$number-$name-$target"
    labelled=()
    [ -z "$product" ] || labelled=(--firmware-version "bench-$number-$name")
    python "$sdk/scripts/render_template.py" --output "$project" --sdk-path "$sdk" --board "$target" \
      --environment production "${identity[@]}" "${labelled[@]}"
    cp "$here/sketches/$sketch.cpp" "$project/src/main.cpp"
    pio run --project-dir "$project"
    # Fails closed: the chip, the one descriptor, and the product and security version asked for.
    python "$sdk/scripts/inspect_firmware_image.py" "$build" --chip "$target" "${identity[@]}"
    mkdir -p "$image"
    cp "$build/firmware.bin" "$build/bootloader.bin" "$build/partitions.bin" "$here/sketches/$sketch.cpp" "$image/"
    echo "$label" > "$image/identity.txt"
  done
done
ls -l "$out"/*/firmware.bin
