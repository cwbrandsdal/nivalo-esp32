#!/usr/bin/env bash
# The host behavior tests as CI runs them, beside its other steps (.github/workflows/ci.yml): configure, build through
# ccache, and run every test, several at once, all at a lower priority than the board builds. Writes everything to LOG
# and then, once it has all ended, its exit code to LOG.exit.
#
#   host-tests.sh BUILD_DIR LOG
set -u
build=$1
log=$2
renice -n 10 $$ > /dev/null
(
    set -e
    cmake -S tests/host -B "$build" -DCMAKE_BUILD_TYPE=Release -DNIVALO_PROTOCOL_DIR="$NIVALO_PROTOCOL_DIR" \
        -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
    cmake --build "$build" --parallel
    ctest --test-dir "$build" --output-on-failure --parallel "$(nproc)"
) > "$log" 2>&1
code=$?
{
    echo "host behavior tests: exit code $code after $SECONDS s"
    ccache --show-stats
} >> "$log" 2>&1
echo "$code" > "$log.exit.tmp"
mv "$log.exit.tmp" "$log.exit"
