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

## Building and running

```bash
bash wasm/build.sh            # Emscripten in Docker → wasm/web/vigenere.{js,wasm}
make && bash wasm/test.sh     # same best 50 as native (helloworld / secret, key lengths 1-7)
python3 -m http.server 8765   # from the repository root, then open
                              # http://localhost:8765/wasm/web/index.html
```

The test page (`wasm/web/index.html`) loads the word list and tables of a language from `txt/`
once, hands them to its workers (`worker.js`, driven by `pool.js`), and searches a ciphertext
with live progress, cancel and the best candidates. `engine.js` is the same search on one
module without workers, used by `wasm/test_node.js`.

`wasm/web/stress.html` runs only the stress case (25 letters, key lengths 1-12) with a worker
count and memory limit to choose, for trying phones: it shows the time, the memory and the rank
of the true plaintext, and a short report to copy. To open it from a phone on the same network:
`python3 -m http.server 8766 --bind 0.0.0.0` from the repository root, then
`http://<this computer's address>:8766/wasm/web/stress.html`.

## Not yet done

- The tables are downloaded as text, about 30 MB (less compressed).
- Calibration: choosing the split depth, buffer and number of workers from the device.
- Not measured on a phone yet.
