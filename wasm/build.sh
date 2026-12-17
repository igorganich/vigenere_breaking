#!/usr/bin/env bash
# Build the WebAssembly module (wasm/web/vigenere.{js,wasm}) with Emscripten in Docker:
#   bash wasm/build.sh
# Needs Docker; the first run pulls emscripten/emsdk (about 1.5 GB) and fills
# wasm/.emcache with Emscripten's system libraries (a few minutes).
set -euo pipefail
cd "$(dirname "$0")/.."
IMAGE=emscripten/emsdk:4.0.10
mkdir -p wasm/.emcache wasm/web
docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/src" -w /src -e EM_CACHE=/src/wasm/.emcache "$IMAGE" \
  em++ -std=c++17 -O3 -fwasm-exceptions -Isrc \
    wasm/api.cpp src/dp.cpp src/index.cpp src/rescore.cpp src/gpt2.cpp \
    -lembind \
    -sMODULARIZE=1 -sEXPORT_NAME=VigenereModule -sENVIRONMENT=worker,node \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=32MB -sMAXIMUM_MEMORY=2GB -sABORTING_MALLOC=0 \
    -sFORCE_FILESYSTEM=1 -sEXPORTED_RUNTIME_METHODS=FS \
    -o wasm/web/vigenere.js
ls -l wasm/web/vigenere.js wasm/web/vigenere.wasm
