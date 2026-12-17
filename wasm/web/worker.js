// Web Worker: one WebAssembly module (wasm/api.cpp) serving requests from the page's pool
// (pool.js).  Every request carries an id, and its reply the same id.  The search runs one
// part per request, so the page decides which worker searches what.
//
//   {id, type: 'load', lang, files: {name: ArrayBuffer}}  -> {id, words, heapMB}
//   {id, type: 'start', text, opts}                       -> {id, plan}   (a new search)
//   {id, type: 'run', unit: [kl, depth, part, parts], limit} -> {id, r, heapMB}
//   {id, type: 'drop', kl}                                -> {id}
//   {id, type: 'best', kls}                               -> {id, lists: {kl: [[score, record], ...]}}
//   {id, type: 'describe', records}                       -> {id, list}
//   Errors: {id, error}
importScripts('vigenere.js');

let M = null;

function call(json) {
  const v = JSON.parse(json);
  if (v && v.error) throw new Error(v.error);
  return v;
}

const handlers = {
  async load(m) {
    if (!M) M = await VigenereModule();
    M.FS.mkdirTree('/data/' + m.lang);
    for (const [name, buf] of Object.entries(m.files)) M.FS.writeFile(`/data/${m.lang}/${name}`, new Uint8Array(buf));
    try {
      const r = call(M.load(m.lang));
      return {words: r.words, heapMB: M.heapMB()};
    } finally {
      for (const name of Object.keys(m.files)) { try { M.FS.unlink(`/data/${m.lang}/${name}`); } catch (e) {} }
    }
  },
  start(m) {
    const o = m.opts;
    return {plan: call(M.start(m.text, o.maxKeyLength, o.depth, o.top, o.buffer, o.maxBytes))};
  },
  run(m) {
    const [kl, depth, part, parts] = m.unit;
    return {r: call(M.run(kl, depth, part, parts, m.limit)), heapMB: M.heapMB()};
  },
  drop(m) { call(M.drop(m.kl)); return {}; },
  best(m) {
    const lists = {};
    for (const kl of m.kls) lists[kl] = call(M.best(kl));
    return {lists};
  },
  describe(m) { return {list: call(M.describe(JSON.stringify(m.records)))}; },
};

onmessage = async (e) => {
  const m = e.data;
  try {
    if (!M && m.type !== 'load') throw new Error('no language loaded');
    const out = await handlers[m.type](m);
    postMessage(Object.assign({id: m.id}, out));
  } catch (err) {
    postMessage({id: m.id, error: String(err.message || err)});
  }
};
