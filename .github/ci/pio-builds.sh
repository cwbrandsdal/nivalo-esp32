#!/usr/bin/env bash
# PlatformIO builds side by side, for .github/workflows/ci.yml: at most JOBS at a time, each in a project folder of its
# own (PlatformIO builds one folder's environments one after another, and two builds in one folder would share its
# build state). A build's compiles keep the cores busy only part of the time; the rest is one core's (finding the
# libraries, linking, making the image).
#
#   pio-builds.sh JOBS LOGS NAME=PROJECT[:ENVIRONMENT,...]...
#
# Without environments a build makes the project's default ones. NAME's output goes to LOGS/NAME.log and its exit code
# to LOGS/NAME.exit. Once all have ended, each build's output is printed, in the order given, and the exit code is 1
# if any build failed, except one whose NAME starts with "!": its result is the caller's to check.
set -u
jobs=$1
logs=$2
shift 2
mkdir -p "$logs"
names=()
for spec in "$@"; do
    name=${spec%%=*}
    file=${name#!}
    rest=${spec#*=}
    project=${rest%%:*}
    arguments=(--project-dir "$project")
    if [ "$rest" != "$project" ]; then
        IFS=, read -ra environments <<< "${rest#*:}"
        for environment in "${environments[@]}"; do arguments+=(--environment "$environment"); done
    fi
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do wait -n || true; done
    (
        start=$SECONDS
        pio run "${arguments[@]}" > "$logs/$file.log" 2>&1
        echo "$? $((SECONDS - start))" > "$logs/$file.exit"
    ) &
    names+=("$name")
done
wait
failed=0
for name in "${names[@]}"; do
    file=${name#!}
    read -r code seconds < "$logs/$file.exit"
    echo "::group::$file: exit code $code after $seconds s"
    cat "$logs/$file.log"
    echo "::endgroup::"
    if [ "$code" != 0 ] && [ "$name" = "$file" ]; then
        tail -n 40 "$logs/$file.log"
        echo "::error::the build $file failed (exit code $code)"
        failed=1
    fi
done
exit "$failed"
