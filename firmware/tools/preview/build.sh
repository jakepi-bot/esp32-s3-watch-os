#!/usr/bin/env bash
set -euo pipefail
PV="$(cd "$(dirname "$0")" && pwd)"
ROOT="$PV/../.."
LV="$ROOT/managed_components/lvgl__lvgl"
OUT="$PV/build"
mkdir -p "$OUT"

# gcc response file (a process-substitution @arg does not work)
find "$LV/src" -name '*.c' | sed 's/.*/"&"/' | tr '\n' ' ' > "$OUT/lvgl_args.txt"

gcc -O1 -g -o "$OUT/preview" \
    -DLV_CONF_INCLUDE_SIMPLE \
    -I"$PV" -I"$PV/shim" -I"$LV" -I"$LV/src" -I"$ROOT/main" \
    "$PV/harness.c" \
    "$ROOT/main/face_digital.c" "$ROOT/main/face_minimal.c" \
    "$ROOT/main/fonts/time_120.c" \
    @"$OUT/lvgl_args.txt" \
    -lm
echo "built $OUT/preview"
