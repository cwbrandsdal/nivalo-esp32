#!/usr/bin/env bash
# TEMPORARY (#152): sizes, stack chains and the bench images for settings. Removed before the merge.
#
#   build.sh <sdk-checkout> <output-dir>
#
# Hello before (the branch's merge base with main) and after (the checkout), and the settings sketch after, for the
# ESP32-S3 and the ESP32-C3, production, USB only, as the starter template builds them, with -fstack-usage and
# -fcallgraph-info=su. Per build: the sizes, the static symbols, the deepest call chains from the sketch's task and
# the service task. The settings images are the bench's. Needs Python 3 and PlatformIO 6.2.0.
set -euo pipefail
sdk=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
base=$(git -C "$sdk" merge-base HEAD origin/main)
mkdir -p "$work/before"
git -C "$sdk" archive "$base" | tar -xf - -C "$work/before"
echo "before $base, after $(git -C "$sdk" rev-parse HEAD)" > "$out/commits.txt"
roots=(_Z5setupv _Z4loopv _ZN12_GLOBAL__N_1L10runServiceEPv _ZN12NivaloDevice12mqttCallbackEPcPhj
       _ZN12NivaloDevice15serviceSettingsEv _ZN12NivaloDevice11sealCatalogEv _ZN12NivaloDevice11publishPollEv
       _ZN14NivaloSettings5checkERK17NivaloSettingsSet _ZN14NivaloSettings5applyEv _ZN14NivaloSettings5writeEv
       _ZN14NivaloSettings5startER17NivaloDeviceStorePKc)
build() {  # $1: tag, $2: sdk folder, $3: sketch file
  local tag=$1 tree=$2 sketch=$3 project="$work/$1"
  # A build cache of its own: an object taken from the cache has no call-graph file in the build.
  export PLATFORMIO_BUILD_CACHE_DIR="$work/objects-$tag"
  mkdir -p "$PLATFORMIO_BUILD_CACHE_DIR"
  python "$tree/scripts/render_template.py" --output "$project" --sdk-path "$tree" --environment production > /dev/null
  cp "$sketch" "$project/src/main.cpp"
  sed -i 's#^    -DNIVALO_STATUS_NEOPIXEL_ENABLED=0#    -DNIVALO_STATUS_NEOPIXEL_ENABLED=0\n    -fstack-usage\n    -fcallgraph-info=su#' \
    "$project/platformio.ini"
  pio run --project-dir "$project" -e esp32s3 -e esp32c3 > "$out/$tag.log" 2>&1 || { tail -40 "$out/$tag.log"; exit 1; }
  for target in esp32s3 esp32c3; do
    local build="$project/.pio/build/$target" result="$out/$tag-$target"
    mkdir -p "$result"
    find "$build" -name "*.ci" -exec cat {} + > "$result/all.ci"
    local nm
    nm=$(ls "$HOME"/.platformio/packages/toolchain-*/bin/*-elf-nm | grep -E "$( [ $target = esp32c3 ] && echo riscv32 || echo xtensa-esp32s3)" | head -1)
    "$nm" -S -t d --size-sort -C "$build/firmware.elf" | awk '$3 ~ /^[bBdD]$/' > "$result/static.txt"
    {
      echo "firmware.bin $(stat -c %s "$build/firmware.bin")"
      grep -A2 "Processing $target " "$out/$tag.log" | grep -E "RAM:|Flash:" || true
      python "$here/chains.py" "$result/all.ci" "${roots[@]}"
    } > "$result/summary.txt"
    if [ "$tag" = settings-after ] || [ "$tag" = settings-v2 ]; then
      mkdir -p "$out/images/$tag-$target"
      cp "$build/firmware.bin" "$build/bootloader.bin" "$build/partitions.bin" "$sketch" "$out/images/$tag-$target/"
    fi
  done
}
build hello-before "$work/before" "$sdk/templates/platformio/src/main.cpp"
build hello-after "$sdk" "$sdk/templates/platformio/src/main.cpp"
build settings-after "$sdk" "$sdk/tests/host/virtual_settings.cpp"
build settings-v2 "$sdk" "$here/settings_v2.cpp"
for target in esp32s3 esp32c3; do
  echo "##### $target: static symbols of Hello that differ" >> "$out/static-diff.txt"
  diff <(cut -d' ' -f2- "$out/hello-before-$target/static.txt" | sort -k3) \
       <(cut -d' ' -f2- "$out/hello-after-$target/static.txt" | sort -k3) >> "$out/static-diff.txt" || true
done
cat "$out/static-diff.txt"
for result in "$out"/*-esp32*/summary.txt; do echo "##### $result"; head -4 "$result"; done
