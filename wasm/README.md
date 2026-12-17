# WebAssembly build (proof of concept)

The search and the trigram ranking of `bin/vigenere crack`, compiled to WebAssembly to run in a
browser, phones included. It keeps only the best candidates (`crack_top` in `src/index.cpp`), so
it needs no index file and its memory does not grow with the number of candidates. GPT-2 is not
included.

## How it fits a small machine

- **Split by key prefix.** Every key length from 5 up is searched in 26 or 676 parts, one per
  first key letter or pair of letters (`SearchOptions::prefix`). The parts find the same keys
  as the whole search, each once. On 25 letters with key length 12 the whole search needs
  3.6 GB; in 676 parts the whole process peaks at about 210 MB natively.
- **Units.** The worker runs one part at a time (`CrackSession`, `wasm/api.cpp`) and gets back
  to its event loop in between, so progress is shown and a run can be cancelled; the best so
  far is kept. Units could also be spread over several workers whose lists are merged.
- **A memory limit per part.** A part whose stored columns outgrow `SearchOptions::max_bytes`
  stops before it hands out any key and is searched again as 26 parts with one more key letter
  fixed (the test page's "search memory limit", default 64 MB). Only heavy parts pay for the
  finer split.
- **Small buffers.** `SearchOptions::buffer` bounds the states held before deduplication.
- **Tables streamed.** The count tables are parsed line by line from 1 MB blocks: loading the
  English tables takes 108 MB of WebAssembly memory (it was 250 MB).

Measured in Node (one worker, this desktop), 25 letters with key lengths 1-12, 152 million
candidates, the same list as native: 36 minutes and 269 MB of WebAssembly memory with the
64 MB limit (35 parts split further); 28 minutes and 519 MB without it.

The list is the same as the native one: `bash wasm/test.sh` compares the best candidates of the
WebAssembly build (run in Node) with `bin/vigenere crack` for a ciphertext.

## Building and running

```bash
bash wasm/build.sh            # Emscripten in Docker → wasm/web/vigenere.{js,wasm}
make && bash wasm/test.sh     # same best 50 as native (helloworld / secret, key lengths 1-7)
python3 -m http.server 8765   # from the repository root, then open
                              # http://localhost:8765/wasm/web/index.html
```

The test page (`wasm/web/index.html`) loads the word list and tables of a language from `txt/`
and searches a ciphertext in a Web Worker (`worker.js`, driving `engine.js`), with live progress,
cancel and the best candidates.

## Not yet done

- The memory limit is checked once a column is complete, so the column that crosses it can be
  several times the limit: checking while it is built would bring the peak closer to
  108 MB + the limit. WebAssembly never gives memory back, so every peak counts.
- The tables are downloaded as text, about 30 MB (less compressed).
- One worker. Several workers, each with its own module, would split the units.
- Calibration: choosing the split depth, buffer and number of workers from the device.
- Not measured on a phone yet.
