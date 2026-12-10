#!/usr/bin/env bash
set -euo pipefail
PV="$(cd "$(dirname "$0")" && pwd)"
ROOT="$PV/../.."
LV="$ROOT/managed_components/lvgl__lvgl"
OUT="$PV/build"
mkdir -p "$OUT"

# gcc response file (a process-substitution @arg does not work)
find "$LV/src" -name '*.c' | sed 's/.*/"&"/' | tr '\n' ' ' > "$OUT/lvgl_args_calc.txt"

gcc -O1 -g -o "$OUT/calc_preview" \
    -DLV_CONF_INCLUDE_SIMPLE \
    -I"$PV" -I"$PV/shim" -I"$LV" -I"$LV/src" -I"$ROOT/main" \
    "$PV/calc_preview.c" \
    "$ROOT/main/apps_calc.c" \
    @"$OUT/lvgl_args_calc.txt" \
    -lm
echo "built $OUT/calc_preview"
