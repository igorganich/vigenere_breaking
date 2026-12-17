# WebAssembly build (proof of concept)

The search and the trigram ranking of `bin/vigenere crack`, compiled to WebAssembly to run in a
browser, phones included. It keeps only the best candidates (`crack_top` in `src/index.cpp`), so
it needs no index file and its memory does not grow with the number of candidates. GPT-2 can
re-rank the best candidates afterwards, as an option.

## Try it

Everything runs on one computer, which serves the pages; any browser on it, or any phone or
computer on the same network, can open them. Branch `wasm-poc`.

**You need:** Linux or macOS with Docker (for Emscripten, nothing else to install), `make` and a
C++17 compiler, Python 3, `openssl` and `curl`; about 6 GB of disk with all GPT-2 models.

**1. Build** (once; the first run pulls the Emscripten image, about 1.5 GB):

```bash
git clone https://github.com/igorganich/vigenere_breaking.git
cd vigenere_breaking
git checkout wasm-poc
make                          # native tools (bin/), used to make the GPT-2 files
bash wasm/build.sh            # the search  -> wasm/web/vigenere.{js,wasm}
bash wasm/build_gpt2.sh       # GPT-2       -> wasm/web/gpt2.{js,wasm}
```

**2. GPT-2 models** (optional: without them the search works and the re-ranking says there is
no model). Each language downloads 550-670 MB from Hugging Face and writes about 920 MB:

```bash
bash tools/get_gpt2.sh        # English;  bash tools/get_gpt2.sh de  /  uk
bash wasm/make_gpt2_models.sh # the browser files, for every language downloaded
```

**3. Serve:**

```bash
python3 wasm/serve.py         # this computer only: http://localhost:8765/wasm/web/index.html
python3 wasm/serve.py --lan   # phones and other computers on the network, over HTTPS
```

The script prints the addresses to open. With `--lan` the certificate is self-signed: the
browser warns once ("Advanced", then "Proceed"). HTTPS (or localhost) matters: only there can
the page see the device's memory, to suggest workers and the GPT-2 model, and keep the model
between visits. If a phone cannot connect, allow port 8443 in this computer's firewall (or
pick another with `--port`). Ctrl+C stops the server.

**What to open:**

- `index.html`: any ciphertext (2-25 letters) in English, German or Ukrainian, with examples.
  Search, then optionally "Re-rank with GPT-2".
- `stress.html`: the hardest case the tool takes (25 letters, key lengths 1-12, 152 million
  candidates). It suggests workers for the device; after the search and the GPT-2 step it
  shows a report to copy and send back. On a desktop it takes a few minutes, on a phone 10-15;
  keep the tab in front and the screen on.

The pages suggest the number of workers, the GPT-2 model and how many candidates to re-rank;
every choice can be changed before starting.

## How it fits a small machine

- **Split by key prefix.** Every key length from 5 up is searched in 26 or 676 parts, one per
  first key letter or pair of letters (`SearchOptions::prefix`). The parts find the same keys
  as the whole search, each once. On 25 letters with key length 12 the whole search needs
  3.6 GB; in 676 parts the whole process peaks at about 210 MB natively.
- **Units and workers.** A worker searches one part per request (`CrackSession`,
  `wasm/api.cpp`). The page (`pool.js`) keeps the queue of parts and hands them to several
  workers, each with its own WebAssembly module and about 190 MB; it merges their best lists at
  the end. Key lengths are skipped for too many candidates exactly as in the sequential search.
  Progress is shown and a run can be cancelled; the best of what was searched is kept. The
  default number of workers comes from the device: one per core but one on a desktop, half the
  cores on a phone (the others are usually slow cores), and at most a quarter of the memory
  where the browser tells it (Chromium on secure pages); 2 at most on phones that do not.
- **A memory limit per part.** A part whose columns would outgrow `SearchOptions::max_bytes`
  stops as soon as the column being built would take more, before it hands out any key, and is searched again as 26 parts with one more key letter
  fixed (the test page's "search memory limit", default 64 MB). Only heavy parts pay for the
  finer split.
- **Small buffers.** `SearchOptions::buffer` bounds the states held before deduplication.
- **Tables streamed.** The count tables are parsed line by line from 1 MB blocks: loading the
  English tables takes 108 MB of WebAssembly memory (it was 250 MB).

Measured in Node (one worker, this desktop), 25 letters with key lengths 1-12, 152 million
candidates, the same list as native: 32 minutes and 187 MB of WebAssembly memory with the
64 MB limit (35 parts split further); 28 minutes and 519 MB without it. In the browser with 8
workers: 4.4 minutes and 1.5 GB in all (187 MB per worker), the same list. On an Android
phone (8 cores, Chrome 159) with 2 workers: 15 minutes and 373 MB in all; with 4 workers:
8.8 minutes and 747 MB in all; with 7 workers: 7.5 minutes and 1.3 GB in all (more workers than
fast cores add little). All three found the same 152 million candidates and put the true
plaintext at rank 17, as on the desktop.

The list is the same as the native one: `bash wasm/test.sh` compares the best candidates of the
WebAssembly build (run in Node) with `bin/vigenere crack` for a ciphertext.

## Building and testing

```bash
bash wasm/build.sh            # Emscripten in Docker → wasm/web/vigenere.{js,wasm}
make && bash wasm/test.sh     # same best 50 as native (helloworld / secret, key lengths 1-7)
python3 wasm/serve.py         # then http://localhost:8765/wasm/web/index.html
```

The test page (`wasm/web/index.html`) loads the word list and tables of a language from `txt/`
once, hands them to its workers (`worker.js`, driven by `pool.js`), and searches a ciphertext
with live progress, cancel and the best candidates. `engine.js` is the same search on one
module without workers, used by `wasm/test_node.js`.

`wasm/web/stress.html` runs only the stress case (25 letters, key lengths 1-12) with a worker
count and memory limit to choose, for trying phones: it shows the time, the memory and the rank
of the true plaintext, and a short report to copy. To open it from a phone on the same network:
`python3 wasm/serve.py --lan` (see [Try it](#try-it)).

## GPT-2 re-ranking (optional)

After a search, the pages offer to re-rank the best candidates with GPT-2, as
`bin/vigenere crack` does: each is read as a sentence ("I am told to go and see it by four.",
from `lm_sentence`, which `describe` now returns) and the shortlist is ordered by
log P_GPT-2(sentence) - key length * ln A, ties by trigram rank; the rest keep the trigram
order. The search workers are closed first, to free their memory.

- **Its own module.** `src/gpt2.cpp` builds to `wasm/web/gpt2.{js,wasm}` (`bash
  wasm/build_gpt2.sh`), with a WebAssembly SIMD matrix kernel next to the AVX2 one. The page
  loads it only for the re-ranking, in workers (`gpt2_worker.js`, driven by `rerank.js`), each
  with its own copy of the model.
- **Compact model files.** `bash wasm/make_gpt2_models.sh [en|de|uk]` (after
  `tools/get_gpt2.sh [de|uk]`) writes three files per language to `models/<gpt2 dir>/web/` with
  `bin/gpt2_compact`: the weight matrices already in
  panels, the token embeddings once (they were held twice: as read and packed for the output
  layer, also natively), read in place from one block of memory that the download is streamed
  into. Products are always in float32; stored weights are turned into floats a panel at a time.

  | Model | File | Memory per worker | Scores vs float32 (1,000 sentences each: 2 English, 1 German, 1 Ukrainian) |
  |---|---|---|---|
  | full (float32) | 498-501 MB | about 600 MB | the same as native (within 0.0002 nats) |
  | 16-bit | 251-255 MB | about 370 MB | within 0.013 nats (en), 0.009 (de), 0.004 (uk): only candidates that close swap; the same first |
  | light (8-bit layers, 16-bit embeddings) | 166-170 MB | about 250 MB | within 0.72 nats (en), 1.06 (de), 0.95 (uk): pairs up to 1.7 nats apart can swap; the same first |

  All 8-bit (129 MB) moved scores by up to 4 nats, also with a scale per 32 or 64 rows, and is
  not offered; the token embeddings are what 8 bits hurt most.
- **Kept by the browser.** The file is downloaded once and kept in the Cache, in 64 MB pieces
  (one 500 MB entry fails in Chromium). The Cache needs a secure page (HTTPS or localhost);
  on plain HTTP the model is kept for the visit only.
- **Suggestions by device** (`rerank.js`, all can be changed): the full model on devices that
  report 8 GB (Chrome's most; phones too) or desktops with 8+ cores that do not report memory,
  16-bit at 4 GB and wherever memory is not reported (Safari, Firefox), light below 4 GB. Workers: as for the
  search (half the cores on phones), within a quarter of the memory at the model's size per
  worker; 1 on phones that do not report memory. Shortlist: the largest of 1,000, 2,000, 5,000,
  10,000 and 20,000 that should take about 3 minutes (160 ms per sentence per worker on a
  desktop, 200 on a phone, until measured), at least 1,000, at most what the search kept.
  Progress shows the time left; Stop keeps the re-ranking of the sentences read.

`node wasm/test_gpt2_node.js MODEL [<index>.lm [TOLERANCE]]` (in the emsdk Docker image)
checks a model (`models/gpt2` or a compact file) against the reference scores and every
sentence of a native rescoring; `bin/gpt2_compact compare` does the same natively.

Measured on this desktop: one thread in Node, the best 1,000 of the 25-letter ciphertext (key
lengths 1-10), about 155-160 ms per sentence with any of the three models (native with
AVX2/FMA: 79 ms). In the browser, helloworld/secret (key lengths 1-8), the best 1,000 on 4
workers: 18 s with the full model, 23 s with the 16-bit one; the same first three and scores as
native. The German and Ukrainian examples of the test page: the same first three as native
(16-bit and light). The stress case with the full model on 8 workers: the best 1,000 in 18 s,
the true plaintext first (17th by trigram).

On an Android phone (8 cores, Chrome 159, "8 GB"), the stress case: the search on 4 workers in
8.7 minutes, then the full model on 3 workers: downloaded in 38 s over Wi-Fi, loaded in 2.8 s,
the best 1,000 in 54 s (155 ms per sentence per worker, as on the desktop), 1.8 GB in all, and
the true plaintext first.

## Not yet done

- The tables are downloaded as text, about 30 MB (less compressed).
- Calibration: choosing the split depth, buffer and number of workers from the device.
