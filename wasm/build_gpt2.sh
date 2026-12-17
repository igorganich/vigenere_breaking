#!/usr/bin/env bash
# Build the GPT-2 WebAssembly module (wasm/web/gpt2.{js,wasm}) with Emscripten in Docker:
#   bash wasm/build_gpt2.sh
# A module of its own, apart from the search (wasm/build.sh): it is loaded only for the
# GPT-2 re-ranking.  Uses WebAssembly SIMD (all current browsers).
set -euo pipefail
cd "$(dirname "$0")/.."
IMAGE=emscripten/emsdk:4.0.10
mkdir -p wasm/.emcache wasm/web
docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/src" -w /src -e EM_CACHE=/src/wasm/.emcache "$IMAGE" \
  em++ -std=c++17 -O3 -msimd128 -fwasm-exceptions -Isrc \
    wasm/gpt2_api.cpp src/gpt2.cpp src/dp.cpp \
    -lembind -lnodefs.js \
    -sMODULARIZE=1 -sEXPORT_NAME=Gpt2Module -sENVIRONMENT=worker,node \
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=32MB -sMAXIMUM_MEMORY=4GB -sABORTING_MALLOC=0 \
    -sFORCE_FILESYSTEM=1 -sEXPORTED_FUNCTIONS=_malloc,_free -sEXPORTED_RUNTIME_METHODS=FS,NODEFS,HEAPU8 \
    -o wasm/web/gpt2.js
ls -l wasm/web/gpt2.js wasm/web/gpt2.wasm
