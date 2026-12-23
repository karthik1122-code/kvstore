#!/bin/sh
# Builds site/kvstore.wasm from the same src/ the native library uses.
#   python3 -m venv .zig && .zig/bin/pip install ziglang==0.17.1
#   ZIG=".zig/bin/python -m ziglang" sh web/build.sh
set -eu
cd "$(dirname "$0")/.."
${ZIG:-zig} c++ -target wasm32-wasi -mexec-model=reactor -std=c++17 -Os \
  -fno-exceptions -fno-rtti -include web/one_thread.h -Iinclude -Isrc \
  web/engine.cpp src/store.cpp src/record.cpp -Wl,--strip-all -o site/kvstore.wasm
