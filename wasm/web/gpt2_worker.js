// Web Worker: one GPT-2 WebAssembly module (wasm/gpt2_api.cpp) for the re-ranking pool
// (rerank.js).  Every request carries an id, and its reply the same id.
//
//   {id, type: 'load', url, cache, parts, size} -> {id, ms, heapMB}
//        a compact model file (bin/gpt2_compact): from the Cache named `cache`, in `parts`
//        entries url?part=0, 1, ... of `size` bytes in all (rerank.js stores them), or from `url`
//   {id, type: 'score', texts}      -> {id, lp, ms, heapMB}   total log P of each text, in nats
//   Errors: {id, error}
importScripts('gpt2.js');

let M = null;

function call(json) {
  const v = JSON.parse(json);
  if (v && v.error) throw new Error(v.error);
  return v;
}

// Copy a stream into the module's memory at ptr + off (at most up to ptr + size).
async function copy(reader, ptr, off, size) {
  for (;;) {
    const {done, value} = await reader.read();
    if (done) return off;
    if (off + value.length > size) throw new Error('the GPT-2 model is larger than announced');
    M.HEAPU8.set(value, ptr + off);             // HEAPU8 read anew: memory may have grown
    off += value.length;
  }
}

// The model is read in blocks straight into the module's memory, so the file is held only once.
async function load(m) {
  const t0 = performance.now();
  if (!M) M = await Gpt2Module();
  if (m.cache && m.parts) {
    const cache = await caches.open(m.cache);
    const ptr = M._malloc(m.size);
    if (!ptr) throw new Error(`not enough memory for the GPT-2 model (${(m.size / 1e6).toFixed(0)} MB)`);
    let off = 0;
    try {
      for (let i = 0; i < m.parts; i++) {
        const res = await cache.match(`${m.url}?part=${i}`);
        if (!res) throw new Error('the stored GPT-2 model is incomplete');
        off = await copy(res.body.getReader(), ptr, off, m.size);
      }
      if (off !== m.size) throw new Error('the stored GPT-2 model is incomplete');
    } catch (e) {
      M._free(ptr);
      throw e;
    }
    call(M.loadCompact(ptr, m.size));
    return {ms: performance.now() - t0, heapMB: M.heapMB()};
  }
  const res = await fetch(m.url);
  if (!res.ok) throw new Error(`cannot fetch the GPT-2 model (${res.status})`);
  let size = +res.headers.get('Content-Length');
  if (!size || res.headers.get('Content-Encoding')) {
    // Size unknown (or of the compressed body): read it whole first, holding it twice briefly.
    const bytes = new Uint8Array(await res.arrayBuffer());
    const p = M._malloc(bytes.length);
    if (!p) throw new Error(`not enough memory for the GPT-2 model (${(bytes.length / 1e6).toFixed(0)} MB)`);
    M.HEAPU8.set(bytes, p);
    call(M.loadCompact(p, bytes.length));
    return {ms: performance.now() - t0, heapMB: M.heapMB()};
  }
  const ptr = M._malloc(size);
  if (!ptr) throw new Error(`not enough memory for the GPT-2 model (${(size / 1e6).toFixed(0)} MB)`);
  try {
    const off = await copy(res.body.getReader(), ptr, 0, size);
    if (off !== size) throw new Error('the GPT-2 model download was cut short');
  } catch (e) {
    M._free(ptr);
    throw e;
  }
  call(M.loadCompact(ptr, size));               // the model keeps (and later frees) the block
  return {ms: performance.now() - t0, heapMB: M.heapMB()};
}

const handlers = {
  load,
  score(m) {
    const r = call(M.logprob(JSON.stringify(m.texts)));
    return {lp: r.lp, ms: r.ms, heapMB: M.heapMB()};
  },
};

onmessage = async (e) => {
  const m = e.data;
  try {
    if (!M && m.type !== 'load') throw new Error('no GPT-2 model loaded');
    postMessage(Object.assign({id: m.id}, await handlers[m.type](m)));
  } catch (err) {
    postMessage({id: m.id, error: String(err.message || err)});
  }
};
