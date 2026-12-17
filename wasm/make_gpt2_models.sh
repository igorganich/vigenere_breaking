#!/usr/bin/env bash
# Write the GPT-2 model files the browser downloads, from a Hugging Face GPT-2 in models/
# (tools/get_gpt2.sh [de|uk]), into models/<gpt2 dir>/web/:
#   gpt2-full.bin   float32, the same scores as bin/vigenere              (about 500 MB)
#   gpt2-16bit.bin  16-bit weights: scores within about 0.01 nats, so only
#                   near-ties can swap                                     (about 250 MB)
#   gpt2-light.bin  8-bit layers, 16-bit token embeddings: scores within about
#                   1 nat, so close candidates can swap                    (about 170 MB)
#   bash wasm/make_gpt2_models.sh [en|de|uk|all]        (default: every language downloaded)
set -euo pipefail
cd "$(dirname "$0")/.."
declare -A DIRS=([en]=gpt2 [de]=gpt2-de [uk]=gpt2-uk)
WHICH=${1:-all}
if [[ $WHICH == all ]]; then LANGS=(en de uk); else LANGS=("$WHICH"); fi
make -s bin/gpt2_compact
for lang in "${LANGS[@]}"; do
  dir=models/${DIRS[$lang]:?unknown language $lang}
  if [[ ! -f $dir/model.safetensors ]]; then
    [[ $WHICH == all ]] && { echo "$lang: no $dir (tools/get_gpt2.sh $lang), skipped"; continue; }
    echo "$lang: no $dir (run tools/get_gpt2.sh $lang)" >&2; exit 1
  fi
  mkdir -p "$dir/web"
  bin/gpt2_compact pack "$dir" "$dir/web/gpt2-full.bin" 32
  bin/gpt2_compact pack "$dir" "$dir/web/gpt2-16bit.bin" 16
  bin/gpt2_compact pack "$dir" "$dir/web/gpt2-light.bin" 8 0 16
done
