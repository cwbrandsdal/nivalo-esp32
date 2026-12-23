#!/usr/bin/env bash
# Temporary (#137): one job of .github/workflows/core-trial.yml.  build.sh <job> <output dir>
# The core is the one the branch's template pins; old-* jobs build main (the branch point) on the old core.
# Writes <output>/report.txt ("<job> <env> SUCCESS <firmware.bin bytes> <static RAM bytes>" or "FAILED"), each
# environment's images under <output>/<env>/ and the build log.
set -u
job=$1
out=$2
mkdir -p "$out"
out=$(cd "$out" && pwd)
root=$(pwd)
report=$out/report.txt
platform=$(sed -n 's/^platform = //p' templates/platformio/platformio.ini | head -1)
case $platform in
  *55.03.313*) core=a ;;
  *61.04.00*) core=b ;;
  *) core=old ;;
esac
pio_version=6.2.0
case $job in old-*) pio_version=6.1.19; core=old ;; esac
python -m pip install --disable-pip-version-check -q "platformio==$pio_version"
export PLATFORMIO_BUILD_CACHE_DIR=$HOME/.platformio/build-cache
echo "core $core, platform $platform, PlatformIO $pio_version" > "$out/core.txt"

# run <project dir> <env>...: builds, then records each environment's result and sizes.
run() {
  local dir=$1
  shift
  local args=() e
  for e in "$@"; do args+=(-e "$e"); done
  pio run -d "$dir" -j "$(nproc)" "${args[@]}" > "$out/$job.log" 2>&1
  grep -E "error|warning:|RAM:|Flash:|SUCCESS|FAILED|^Processing" "$out/$job.log" | head -400
  for e in "$@"; do
    local b=$dir/.pio/build/$e
    if [ -f "$b/firmware.bin" ]; then
      mkdir -p "$out/$e"
      cp "$b/firmware.bin" "$b/bootloader.bin" "$b/partitions.bin" "$out/$e/" 2>/dev/null
      local ram
      ram=$(awk -v env="$e" '/^Processing /{cur=$2} cur==env && /^RAM:/{for(i=1;i<=NF;i++) if($i=="used") print $(i+1)}' "$out/$job.log" | tail -1)
      echo "$job $e SUCCESS $(stat -c %s "$b/firmware.bin") ${ram:-?}" >> "$report"
    else
      echo "$job $e FAILED" >> "$report"
    fi
  done
}

sdk=$root
if [[ $job == old-* ]]; then
  base=$(git merge-base HEAD origin/main)
  git worktree add -q "$RUNNER_TEMP/main" "$base"
  sdk=$RUNNER_TEMP/main
  echo "old core from $base" >> "$out/core.txt"
fi

case $job in
  hello-*|old-hello)
    python "$sdk/scripts/render_template.py" --output "$RUNNER_TEMP/hello" --sdk-path "$sdk" --environment production > /dev/null
    if [ "$job" = old-hello ]; then run "$RUNNER_TEMP/hello" esp32 esp32s2 esp32s3 esp32c3; else run "$RUNNER_TEMP/hello" "${job#hello-}"; fi ;;
  kits|old-kits)
    python "$sdk/scripts/render_template.py" --output "$RUNNER_TEMP/kits" --sdk-path "$sdk" --environment production > /dev/null
    run "$RUNNER_TEMP/kits" featheresp32 esp32-s3-devkitc-1 esp32-c3-devkitm-1 ;;
  examples)
    run examples/Esp32Only featheresp32 esp32-s3-devkitc-1 esp32-c3-devkitm-1 featheresp32-staging \
      featheresp32-browser-provisioning featheresp32-production esp32-s3-devkitc-1-staging nodemcu-32s ;;
  bridge)
    run examples/Esp32Stm32Bridge featheresp32 ;;
  libs-*|old-libs-*)
    envs=$(python .github/core-trial/mklibs.py "$RUNNER_TEMP/libs" "$core" "${job##*-}")
    # shellcheck disable=SC2086
    run "$RUNNER_TEMP/libs" $envs ;;
  host)
    python -m pip install --disable-pip-version-check -q cryptography==46.0.7 jsonschema==4.25.1 rfc3339-validator==0.1.4
    cmake -S tests/host -B "$RUNNER_TEMP/host" -DCMAKE_BUILD_TYPE=Release -DNIVALO_PROTOCOL_DIR="$root/.ci/nivalo-protocol" > "$out/host.log" 2>&1 &&
      cmake --build "$RUNNER_TEMP/host" --parallel >> "$out/host.log" 2>&1 &&
      ctest --test-dir "$RUNNER_TEMP/host" --output-on-failure >> "$out/host.log" 2>&1
    code=$?
    grep -E "error|warning:|tests passed|tests failed|Failed|\*\*\*" "$out/host.log" | head -100
    gcc --version | head -1
    echo "host exit $code" >> "$report" ;;
esac
cat "$report" 2>/dev/null
exit 0
