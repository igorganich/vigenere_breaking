// Checks the GPT-2 WebAssembly module (wasm/web/gpt2.js) in Node: the reference scores of
// tests/test_gpt2.cpp, and optionally every sentence of a native rescoring (<index>.lm,
// from `bin/vigenere rescore`), with the time it takes.
//   node wasm/test_gpt2_node.js [MODEL [LM_FILE [TOLERANCE]]]
// MODEL: models/gpt2 (the default) or a compact file (wasm/make_gpt2_models.sh); scores must
// be within TOLERANCE nats of the native float32 ones (default 1e-3), and only candidates
// that close may swap.  Run in the emsdk Docker image (Node), from the repository root.
const fs = require('fs');
const path = require('path');
const Gpt2Module = require('./web/gpt2.js');

// Total log P(text), transformers' GPT2LMHeadModel in float32 (as in tests/test_gpt2.cpp).
const REFERENCE = [
  ['I am told to go and see it by four.', -48.703050],
  ['A jury us coupe frog the autumn.', -82.112824],
  ['Money talks.', -17.284057],
  ['The coffee is too hot.', -27.185964],
  ['Take the last train.', -28.871804],
  ['Gay cops with old enemies ship.', -57.459473],
  ['Checktheseconddrawer.', -39.796507],
];

function call(json) {
  const v = JSON.parse(json);
  if (v.error) throw new Error(v.error);
  return v;
}

(async () => {
  const model = process.argv[2] || 'models/gpt2', lmFile = process.argv[3], tol = +(process.argv[4] || 1e-3);
  const M = await Gpt2Module();
  let loaded;
  if (fs.statSync(model).isDirectory()) {
    M.FS.mkdir('/model');
    M.FS.mount(M.NODEFS, {root: path.resolve(model)}, '/model');
    loaded = call(M.load('/model'));
  } else {                       // a compact file, read into the module's memory as the page does
    const bytes = fs.readFileSync(model);
    const ptr = M._malloc(bytes.length);
    M.HEAPU8.set(bytes, ptr);
    loaded = call(M.loadCompact(ptr, bytes.length));
  }
  console.log(`model: ${model}`);
  console.log(`loaded in ${(loaded.ms / 1000).toFixed(1)} s, ${M.heapMB().toFixed(0)} MB of WebAssembly memory`);

  let failures = 0;
  const ref = call(M.logprob(JSON.stringify(REFERENCE.map(r => r[0]))));
  REFERENCE.forEach(([text, want], i) => {
    const ok = Math.abs(ref.lp[i] - want) < Math.max(tol, 1e-3);
    if (!ok) failures++;
    console.log(`${ok ? 'PASS' : 'FAIL'}  log P("${text}") = ${ref.lp[i].toFixed(6)} (reference ${want.toFixed(6)})`);
  });

  if (lmFile) {
    // Lines after "end": trigram rank, key, score = log P - key length * ln 26, sentence.
    const lines = fs.readFileSync(lmFile, 'utf8').split('\n');
    const rows = lines.slice(lines.indexOf('end') + 1).filter(l => l).map(l => l.split('\t'));
    const texts = rows.map(r => r[3]);
    const native = rows.map(r => +r[2] + r[1].length * Math.log(26));
    const lp = [];
    let ms = 0;
    for (let i = 0; i < texts.length; i += 100) {
      const r = call(M.logprob(JSON.stringify(texts.slice(i, i + 100))));
      lp.push(...r.lp);
      ms += r.ms;
    }
    let worst = 0;
    lp.forEach((v, i) => { worst = Math.max(worst, Math.abs(v - native[i])); });
    // The order by score (log P - key length * ln 26) must be the native one, except for
    // candidates whose native scores are within the tolerance.
    const score = lp.map((v, i) => v - rows[i][1].length * Math.log(26));
    const order = score.map((s, i) => i).sort((a, b) => score[b] - score[a] || +rows[a][0] - +rows[b][0]);
    let swapped = 0, wrong = 0;
    for (let i = 0; i + 1 < order.length; i++) {
      if (order[i] > order[i + 1]) {
        swapped++;
        if (+rows[order[i + 1]][2] - +rows[order[i]][2] > tol) wrong++;
      }
    }
    const ok = worst < tol && wrong === 0;
    if (!ok) failures++;
    console.log(`${ok ? 'PASS' : 'FAIL'}  ${texts.length} sentences: largest difference from native ${worst.toExponential(2)} nats, ` +
                `order the same but ${swapped} near-ties` + (wrong ? `, ${wrong} pairs out of order` : ''));
    console.log(`time: ${(ms / 1000).toFixed(1)} s for ${texts.length} sentences (${(ms / texts.length).toFixed(1)} ms each), ` +
                `${M.heapMB().toFixed(0)} MB of WebAssembly memory`);
  }
  console.log(failures ? `${failures} failed` : 'all passed');
  process.exit(failures ? 1 : 0);
})().catch(e => { console.error(e); process.exit(1); });
