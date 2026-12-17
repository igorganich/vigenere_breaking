// Runs the WebAssembly build in Node and prints the best candidates as JSON lines, to be
// compared with the native `bin/vigenere crack` (wasm/test.sh does both).
//   node wasm/test_node.js LANG CIPHERTEXT MAX_KEY_LENGTH DEPTH TOP [MAX_MB]
// MAX_MB: memory limit of a search part's columns (parts over it are split further).
const fs = require('fs');
const path = require('path');
const VigenereModule = require('./web/vigenere.js');
const {CrackRun} = require('./web/engine.js');

(async () => {
  const [lang, text, maxKeyLength, depth, top, maxMB] = process.argv.slice(2);
  const M = await VigenereModule();
  const src = path.join(__dirname, '..', 'txt', lang);
  M.FS.mkdirTree('/data/' + lang);
  for (const f of fs.readdirSync(src)) M.FS.writeFile(`/data/${lang}/${f}`, fs.readFileSync(path.join(src, f)));
  const t0 = Date.now();
  const loaded = JSON.parse(M.load(lang));
  if (loaded.error) throw new Error(loaded.error);
  for (const f of fs.readdirSync(src)) M.FS.unlink(`/data/${lang}/${f}`);   // the tables are parsed
  const loadS = (Date.now() - t0) / 1000, loadHeapMB = M.heapMB();
  const run = new CrackRun(M, text, {maxKeyLength: +maxKeyLength, depth: +depth, top: +top,
                                       maxBytes: (+maxMB || 0) * 1e6});
  while (run.step()) {}
  const r = run.result();
  for (const c of r.best) console.log(JSON.stringify([c.rank, c.key, c.plain, c.score]));
  console.error(JSON.stringify({load_s: loadS, load_heapMB: loadHeapMB, words: loaded.words, candidates: r.candidates,
    refined: r.refined,
    perKeyLength: r.perKeyLength, notes: r.notes, search_s: r.searchSeconds, total_s: r.seconds,
    peakColumnsMB: r.peakColumnsMB, heapMB: r.heapMB}));
})().catch(e => { console.error(e); process.exit(1); });
