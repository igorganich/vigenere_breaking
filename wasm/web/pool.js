// Runs the search on several Web Workers (worker.js), each with its own WebAssembly module.
// The page keeps the queue of search parts and hands one to each idle worker; a part over
// the memory limit comes back as "too big" and its 26 finer parts go to the front of the
// queue.  The result is the same as one worker's (engine.js) and the native crack_top:
//
// - A key length is skipped when its candidates exceed what max_candidates leaves after the
//   shorter key lengths kept.  Parts of several key lengths run at the same time, so each
//   part is given a limit from what is known so far (never smaller than the final one), and
//   the decision is made once all parts of the key length and of the shorter ones are in.
// - Each worker keeps the best `top` of every key length it searched; the lists are merged.
//
//   const pool = new WorkerPool(4);
//   await pool.load('en', '../../txt');
//   const result = await pool.crack(text, opts, progress => ...);   // pool.cancel() to stop
(function (root) {
  'use strict';

  const FILES = ['words.txt', 'unigrams.txt', 'bigrams.txt', 'trigrams.txt', 'trigram_contexts.txt', 'display.txt'];

  // Better first: higher score, ties by record (the index order).
  function better(a, b) {
    if (a[0] !== b[0]) return b[0] - a[0];
    const x = BigInt(a[1]), y = BigInt(b[1]);
    return x < y ? -1 : x > y ? 1 : 0;
  }

  // Workers for this device.  Each takes about 190 MB with the default memory limit.
  // - Desktop: one per core but one.  Phone: half the cores, as the others are usually slow
  //   (an 8-core phone: 4 workers 8.8 min, 7 workers 7.5 min for 75% more memory).
  // - Where the browser tells the memory (Chromium, secure pages only, at most "8 GB"): at
  //   most a quarter of it.  Where it does not, at most 2 on a phone.
  const WORKER_MB = 190;
  function autoWorkers() {
    const cores = navigator.hardwareConcurrency || 2;
    const mobile = /Android|iPhone|iPad|Mobile/i.test(navigator.userAgent);
    let n = mobile ? Math.floor(cores / 2) : cores - 1;
    if (navigator.deviceMemory) n = Math.min(n, Math.floor(navigator.deviceMemory * 1024 * 0.25 / WORKER_MB));
    else if (mobile) n = Math.min(n, 2);
    return Math.max(1, Math.min(n, 16));
  }

  class WorkerPool {
    constructor(n, url = 'worker.js') {
      this.workers = [];
      for (let i = 0; i < n; i++) this.workers.push(this.spawn(url));
      this.lang = null;
      this.cancelled = false;
    }

    spawn(url) {
      const w = {worker: new Worker(url), next: 0, waiting: new Map(), heapMB: 0};
      w.worker.onmessage = (e) => {
        const m = e.data, p = w.waiting.get(m.id);
        if (!p) return;
        w.waiting.delete(m.id);
        if (m.error) p.reject(new Error(m.error)); else p.resolve(m);
      };
      w.worker.onerror = (e) => { for (const p of w.waiting.values()) p.reject(new Error(e.message)); w.waiting.clear(); };
      return w;
    }

    call(w, msg, transfer) {
      return new Promise((resolve, reject) => {
        const id = ++w.next;
        w.waiting.set(id, {resolve, reject});
        w.worker.postMessage(Object.assign({id}, msg), transfer || []);
      });
    }

    terminate() { for (const w of this.workers) w.worker.terminate(); }

    // Fetch the language's tables once and load them into every worker.
    async load(lang, base) {
      const files = {};
      for (const f of FILES) {
        const res = await fetch(`${base}/${lang}/${f}`);
        if (!res.ok) {
          if (f === 'display.txt') continue;
          throw new Error(`cannot fetch ${lang}/${f} (${res.status})`);
        }
        files[f] = await res.arrayBuffer();
      }
      const out = await Promise.all(this.workers.map(w => this.call(w, {type: 'load', lang, files})
        .then(r => { w.heapMB = r.heapMB; return r; })));
      this.lang = lang;
      return {words: out[0].words, heapMB: this.heapMB()};
    }

    heapMB() { return this.workers.reduce((s, w) => s + w.heapMB, 0); }

    cancel() { this.cancelled = true; }

    async crack(text, options = {}, onProgress = () => {}) {
      const opts = Object.assign({maxKeyLength: 12, depth: 2, top: 1000, buffer: 1e6, maxCandidates: 1e9, maxBytes: 0}, options);
      this.cancelled = false;
      const started = performance.now();
      const plans = await Promise.all(this.workers.map(w => this.call(w, {type: 'start', text, opts})));
      const plan = plans[0].plan, A = plan.alphabet;
      const queue = plan.units.slice();
      const kls = {};                                   // key length -> its state
      for (const [kl, , , parts] of queue) {
        if (!kls[kl]) kls[kl] = {kl, found: 0, kept: 0, over: false, units: 0, done: 0, refined: 0};
        kls[kl].units++;
      }
      const order = Object.keys(kls).map(Number).sort((a, b) => a - b);
      let refined = 0, searchMs = 0, peakColumnsMB = 0;

      // Key lengths are decided in order, as the sequential search does, once each is complete
      // and the shorter ones are decided: skipped if over what max_candidates leaves after the
      // shorter ones kept.  A part's limit counts only decided key lengths, so it is never
      // below the final limit, and a part over it means the key length is over.
      const settle = () => {
        let used = 0;
        for (const k of order) {
          const st = kls[k];
          if (!st.decided) {
            if (st.done < st.units && !st.over) break;
            st.room = Math.max(0, opts.maxCandidates - used);
            st.skipped = st.over || st.found > st.room;
            st.decided = true;
          }
          if (!st.skipped) used += st.kept;
        }
      };
      const roomFor = (kl) => {
        let used = 0;
        for (const k of order) if (k < kl && kls[k].decided && !kls[k].skipped) used += kls[k].kept;
        return Math.max(0, opts.maxCandidates - used);
      };
      const progress = () => {
        let candidates = 0;
        for (const k of order) if (!kls[k].over) candidates += kls[k].kept;
        const active = order.filter(k => kls[k].done < kls[k].units);
        const units = order.reduce((s, k) => s + kls[k].units, 0), done = order.reduce((s, k) => s + kls[k].done, 0);
        onProgress({units, unit: done, keyLength: active.length ? active[0] : null,
                    keyLengths: active, part: active.length ? kls[active[0]].done : 0,
                    parts: active.length ? kls[active[0]].units : 0, candidates,
                    seconds: (performance.now() - started) / 1000, heapMB: this.heapMB(),
                    workers: this.workers.length});
      };

      // Each worker takes parts from the queue until it is empty (or the run is cancelled).
      const work = async (w) => {
        while (queue.length && !this.cancelled) {
          const unit = queue.shift();
          const [kl, depth, part, parts] = unit;
          const st = kls[kl];
          if (st.over) { st.done++; continue; }        // the key length is skipped anyway
          const res = await this.call(w, {type: 'run', unit, limit: Math.max(0, roomFor(kl) - st.found)});
          const r = res.r;
          w.heapMB = res.heapMB;
          searchMs += r.ms;
          if (r.tooBig) {
            if (depth >= kl) throw new Error(`key length ${kl} does not fit in the memory limit`);
            const step = A ** depth, finer = [];
            for (let x = 0; x < A; x++) finer.push([kl, depth + 1, part + x * step, parts * A]);
            queue.unshift(...finer);
            st.units += A - 1;
            refined++;
          } else {
            st.found += r.found; st.kept += r.kept; st.over = st.over || r.over;
            peakColumnsMB = Math.max(peakColumnsMB, r.columnsMB);
            st.done++;
          }
          settle();
          progress();
        }
      };
      progress();
      await Promise.all(this.workers.map(work));

      // Decide each key length in order, as the sequential search does.
      const perKeyLength = [], notes = plan.notes.slice(), keptKls = [];
      let total = 0, partial = null;
      for (const kl of order) {
        const st = kls[kl];
        const room = Math.max(0, opts.maxCandidates - total);    // as settle(); also for a cancelled run
        if (st.over || st.found > room) {
          await Promise.all(this.workers.map(w => this.call(w, {type: 'drop', kl})));
          notes.push(`key length ${kl} skipped: more than ${room} candidates (too ambiguous to list)`);
          continue;
        }
        if (st.done < st.units) {
          if (st.done === 0) continue;               // cancelled before it started
          partial = partial || [];
          partial.push({keyLength: kl, parts: st.done, of: st.units});
        }
        total += st.kept;
        perKeyLength.push([kl, st.kept]);
        keptKls.push(kl);
      }

      // Merge the workers' lists and describe the best.
      let all = [];
      const lists = await Promise.all(this.workers.map(w => this.call(w, {type: 'best', kls: keptKls})));
      for (const l of lists) for (const kl of keptKls) all = all.concat(l.lists[kl]);
      all.sort(better);
      all = all.slice(0, opts.top);
      const described = (await this.call(this.workers[0], {type: 'describe', records: all.map(e => e[1])})).list;
      return {
        cipher: plan.cipher, alphabet: A,
        best: described.map((d, i) => Object.assign({rank: i + 1}, d)),
        perKeyLength, candidates: total, notes, partial,
        complete: !this.cancelled, cancelled: this.cancelled,
        seconds: (performance.now() - started) / 1000, searchSeconds: searchMs / 1000,
        refined, peakColumnsMB, heapMB: this.heapMB(), workers: this.workers.length,
      };
    }
  }

  root.VigenerePool = {WorkerPool, autoWorkers, better};
})(self);
