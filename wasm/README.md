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
- **Small buffers.** `SearchOptions::buffer` bounds the states held before deduplication.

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

- The tables are parsed from text in the browser: about 30 MB to download, and a peak of about
  250 MB of WebAssembly memory while parsing, which WebAssembly never gives back. A prebuilt
  binary format would cut both.
- One worker. Several workers, each with its own module, would split the units.
- Calibration: choosing the split depth, buffer and number of workers from the device.
- Not measured on a phone yet.
