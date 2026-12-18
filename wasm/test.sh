#!/usr/bin/env bash
# Check the WebAssembly build against the native binary: the best TOP candidates (key and
# score) of a ciphertext must be the same, searched in 676 parts per key length in WebAssembly.
#   bash wasm/test.sh [LANG PLAINTEXT KEY MAX_KEY_LENGTH TOP]
# make wasm-test builds what it needs (bin/vigenere, wasm/web/vigenere.js); runs Node in Docker.
set -euo pipefail
cd "$(dirname "$0")/.."
LANG_=${1:-en} PLAIN=${2:-helloworld} KEY=${3:-secret} MAXKL=${4:-7} TOP=${5:-50}
IMAGE=emscripten/emsdk:4.0.10
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
printf '%s' "$PLAIN" > "$WORK/plain.txt"
echo "$KEY" | bin/vigenere -e "$WORK/plain.txt" --lang "$LANG_" > "$WORK/cipher.txt" 2>/dev/null
CIPHER=$(cat "$WORK/cipher.txt")
bin/vigenere crack "$WORK/cipher.txt" "$WORK/run.idx" --lang "$LANG_" --no-lm --top 0 --max-key-length "$MAXKL" 2>/dev/null
bin/vigenere show "$WORK/run.idx" --first "$TOP" | awk '{print $3, $NF}' > "$WORK/native.txt"
docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/src" -w /src "$IMAGE" \
  node wasm/test_node.js "$LANG_" "$CIPHER" "$MAXKL" 2 "$TOP" > "$WORK/wasm.json" 2> "$WORK/wasm.err"
python3 -c "
import json,sys
for l in open('$WORK/wasm.json'): r=json.loads(l); print(r[1], '%.2f' % r[3])" > "$WORK/wasm.txt"
tail -1 "$WORK/wasm.err"
if diff "$WORK/native.txt" "$WORK/wasm.txt" > "$WORK/diff.txt"; then
  echo "PASS  $LANG_ $PLAIN / $KEY (key lengths 1-$MAXKL): the best $TOP are the same as native"
else
  echo "FAIL  $LANG_ $PLAIN / $KEY: lists differ"; head -20 "$WORK/diff.txt"; exit 1
fi
