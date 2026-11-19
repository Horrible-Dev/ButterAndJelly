#!/usr/bin/env bash
# Builds the console target and fails loudly.
#
# Two traps behind that. elf2rpl reports failures as "ERROR:" in capitals, so
# a grep for lowercase "error" misses them, and ${PIPESTATUS[0]} is empty in
# zsh. The exit code decides, not the compiler's or ninja's output.
set -euo pipefail

cd "$(dirname "$0")/.."

export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
export DEVKITPPC="${DEVKITPPC:-/opt/devkitpro/devkitPPC}"

BUILD_DIR="${BUILD_DIR:-build-wiiu}"
LOG=$(mktemp)

if ! cmake --build "$BUILD_DIR" > "$LOG" 2>&1; then
    echo "BUILD FAILED" >&2
    grep -iE 'error|failed|undefined reference' "$LOG" | head -20 >&2
    rm -f "$LOG"
    exit 1
fi

# elf2rpl can return zero while printing errors, so check the output too.
if grep -qiE '^ERROR:|fixRelocations failed' "$LOG"; then
    echo "BUILD REPORTED ERRORS despite succeeding:" >&2
    grep -iE '^ERROR:|fixRelocations' "$LOG" | head -10 >&2
    rm -f "$LOG"
    exit 1
fi

rm -f "$LOG"
echo "built $(ls -lh "$BUILD_DIR"/butterandjelly.wuhb | awk '{print $5}') at $(date +%H:%M:%S)"
