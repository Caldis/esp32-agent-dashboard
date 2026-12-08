#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"   # 仓库根
OUT="$HERE/build"
mkdir -p "$OUT"

# 定位 esp-harness 单一源码根 (支持 sibling 目录、CI 子目录或 ESP_HARNESS_ROOT)
HARNESS_ROOT="${ESP_HARNESS_ROOT:-$ROOT/../esp-harness}"
if [ ! -d "$HARNESS_ROOT/components/esp-harness-console" ]; then
  if [ -d "$ROOT/esp-harness/components/esp-harness-console" ]; then
    HARNESS_ROOT="$ROOT/esp-harness"
  else
    echo "ERROR: cannot find esp-harness components at $HARNESS_ROOT" >&2
    exit 1
  fi
fi

CC="${CC:-}"
if [ -z "$CC" ]; then
  for c in cc gcc clang; do command -v "$c" >/dev/null 2>&1 && { CC="$c"; break; }; done
fi
[ -n "$CC" ] || { echo "ERROR: no C compiler (cc/gcc/clang). Install one (MinGW/clang on Windows)." >&2; exit 1; }

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) EXT="dll"; FPIC="" ;;
  Darwin)               EXT="dylib"; FPIC="-fPIC" ;;
  *)                    EXT="so"; FPIC="-fPIC" ;;
esac
LIB="$OUT/libdash_datalayer.$EXT"

"$CC" -shared $FPIC -std=c11 -g -O0 \
  -I "$HERE/shim_include" \
  -I "$HARNESS_ROOT/components/esp-harness-console/include" \
  -I "$HARNESS_ROOT/components/esp-harness-util/include" \
  -I "$ROOT/main" \
  -I "$ROOT/main/harness" \
  "$ROOT/main/agent_state.c" \
  "$ROOT/main/cjk_font.c" \
  "$HARNESS_ROOT/components/esp-harness-util/src/tiny_json.c" \
  "$ROOT/main/harness/agent_snapshot_apply.c" \
  "$ROOT/main/harness/agent_commands.c" \
  "$HERE/wasm_shim.c" \
  "$HERE/wasm_api.c" \
  -o "$LIB"

echo "built $LIB"
