#!/usr/bin/env bash
# Builds the worker-mode demo module: web/build/worker/demo.wasm.
# Uses the library objects of web/tools/build.sh (builds them first when missing).
#   web/worker/build.sh
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="$HERE/build"
CC=${CC:-clang}
[[ -f "$OUT/libcui.a" ]] || bash "$HERE/tools/build.sh" scenes >/dev/null
mkdir -p "$OUT/worker"
CFLAGS=(--target=wasm32 -O2 -std=c99 -g0
        -mbulk-memory -mnontrapping-fptoint -msign-ext -msimd128
        -fno-stack-protector -fno-exceptions -ffunction-sections -fdata-sections
        -isystem "$HERE/shim/include" -I "$ROOT/include" -I "$ROOT/src"
        -Wno-c11-extensions -Dmain=web_app_main)
"$CC" "${CFLAGS[@]}" -c "$HERE/worker/demo/demo_app.c" -o "$OUT/worker/demo_app.o"
"$CC" "${CFLAGS[@]}" -Wno-unused-function -c "$HERE/host/web_app.c" -o "$OUT/worker/web_app.o"
wasm-ld --no-entry --gc-sections --strip-all -z stack-size=4194304 --initial-memory=25165824 --max-memory=4294967296 \
    "$OUT/worker/demo_app.o" "$OUT/worker/web_app.o" "$OUT/obj/web_host.o" "$OUT/libcui.a" "$OUT/obj/libc.o" \
    -o "$OUT/worker/demo.wasm"
printf 'demo.wasm %d KB\n' $(( $(stat -c %s "$OUT/worker/demo.wasm") / 1024 ))
