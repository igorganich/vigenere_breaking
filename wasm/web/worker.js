// Web Worker: loads a language into the WebAssembly module and runs the search unit by
// unit (engine.js), in slices of about 200 ms, so progress reaches the page and a cancel
// message is seen between units.
//
// Messages in:  {type: 'load', lang, base}   base: URL of the txt/ folder
//               {type: 'crack', text, opts}  opts as CrackRun's
//               {type: 'cancel'}
// Messages out: {type: 'loaded', words, seconds, heapMB} | {type: 'progress', ...}
//               {type: 'result', result} | {type: 'error', message}
importScripts('vigenere.js', 'engine.js');

const FILES = ['words.txt', 'unigrams.txt', 'bigrams.txt', 'trigrams.txt', 'trigram_contexts.txt', 'display.txt'];
const SLICE_MS = 200;
let M = null, run = null, cancelled = false;

async function load(lang, base) {
  const t0 = performance.now();
  if (!M) M = await VigenereModule();
  M.FS.mkdirTree('/data/' + lang);
  for (const f of FILES) {
    const res = await fetch(`${base}/${lang}/${f}`);
    if (!res.ok) {
      if (f === 'display.txt') continue;          // optional
      throw new Error(`cannot fetch ${lang}/${f} (${res.status})`);
    }
    M.FS.writeFile(`/data/${lang}/${f}`, new Uint8Array(await res.arrayBuffer()));
  }
  const r = JSON.parse(M.load(lang));
  for (const f of FILES) { try { M.FS.unlink(`/data/${lang}/${f}`); } catch (e) {} }   // parsed; free the copies
  if (r.error) throw new Error(r.error);
  postMessage({type: 'loaded', words: r.words, seconds: (performance.now() - t0) / 1000, heapMB: M.heapMB()});
}

function slice() {
  try {
    const end = performance.now() + SLICE_MS;
    let more = true;
    while (more && !cancelled && performance.now() < end) more = run.step();
    postMessage(Object.assign({type: 'progress'}, run.progress()));
    if (more && !cancelled) { setTimeout(slice, 0); return; }
    const result = run.result();
    result.cancelled = cancelled;
    postMessage({type: 'result', result});
  } catch (e) {
    postMessage({type: 'error', message: String(e.message || e)});
  }
  run = null;
}

onmessage = async (e) => {
  const m = e.data;
  try {
    if (m.type === 'load') await load(m.lang, m.base);
    else if (m.type === 'crack') {
      if (!M) throw new Error('no language loaded');
      cancelled = false;
      run = new VigenereEngine.CrackRun(M, m.text, m.opts);
      postMessage(Object.assign({type: 'progress', cipher: run.cipher}, run.progress()));
      setTimeout(slice, 0);
    } else if (m.type === 'cancel') cancelled = true;
  } catch (err) {
    postMessage({type: 'error', message: String(err.message || err)});
  }
};
