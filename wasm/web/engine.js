// Drives the WebAssembly search one unit at a time (see wasm/api.cpp): the same rules as
// crack_top in src/index.cpp, so the list equals the native one.  Works in a browser worker
// (importScripts) and in Node (require).
//
//   const run = new CrackRun(Module, text, {maxKeyLength, depth, top, buffer, maxCandidates});
//   while (run.step()) { ...progress: run.progress()... }   // one unit per call
//   run.result()   // {best: [{rank, key, plain, words, score}], perKeyLength, notes, ...}
(function (root) {
  'use strict';

  function call(json) {
    const v = JSON.parse(json);
    if (v && v.error) throw new Error(v.error);
    return v;
  }

  // Better first: higher score, ties by record (the index order).
  function better(a, b) {
    if (a[0] !== b[0]) return b[0] - a[0];
    const x = BigInt(a[1]), y = BigInt(b[1]);
    return x < y ? -1 : x > y ? 1 : 0;
  }

  class CrackRun {
    constructor(M, text, opts = {}) {
      this.M = M;
      this.opts = Object.assign({maxKeyLength: 12, depth: 2, top: 1000, buffer: 1e6, maxCandidates: 1e9,
                                 maxBytes: 0}, opts);
      const plan = call(M.start(text, this.opts.maxKeyLength, this.opts.depth, this.opts.top, this.opts.buffer,
                                this.opts.maxBytes));
      this.alphabet = plan.alphabet;
      this.refined = 0;                        // parts split further to fit maxBytes
      this.cipher = plan.cipher;
      this.units = plan.units;                 // [kl, depth, part, parts]
      this.notes = plan.notes.slice();
      this.i = 0;
      this.total = 0;                          // candidates of finished key lengths
      this.perKeyLength = [];                  // [kl, candidates]
      this.cur = null;                         // the key length being searched
      this.started = Date.now();
      this.ms = 0;                             // time inside the search
      this.peakColumnsMB = 0;
    }

    done() { return this.i >= this.units.length && !this.cur; }

    // Search the next unit.  Returns false once everything is searched.
    step() {
      if (this.i >= this.units.length) { this.finishKeyLength(); return false; }
      const [kl, depth, part, parts] = this.units[this.i];
      if (!this.cur || this.cur.kl !== kl) {
        this.finishKeyLength();
        this.cur = {kl, found: 0, kept: 0, over: false, parts, done: 0,
                    room: this.opts.maxCandidates - Math.min(this.opts.maxCandidates, this.total)};
      }
      const c = this.cur;
      if (!c.over) {
        const r = call(this.M.run(kl, depth, part, parts, c.room - Math.min(c.room, c.found)));
        this.ms += r.ms;
        if (r.tooBig) {
          // Too big for the memory limit: search its parts with one more key letter fixed
          // next (they cover the same keys).  Nothing was kept from it.
          if (depth >= kl) throw new Error(`key length ${kl} does not fit in the memory limit`);
          const A = this.alphabet, step = A ** depth, finer = [];
          for (let x = 0; x < A; x++) finer.push([kl, depth + 1, part + x * step, parts * A]);
          this.units.splice(this.i + 1, 0, ...finer);
          c.parts += A - 1;
          this.refined++;
          this.i++;
          return true;
        }
        c.found += r.found; c.kept += r.kept; c.over = r.over;
        this.peakColumnsMB = Math.max(this.peakColumnsMB, r.columnsMB);
      }
      c.done++;
      this.i++;
      return true;
    }

    finishKeyLength() {
      const c = this.cur;
      if (!c) return;
      this.cur = null;
      if (c.over) {
        this.M.drop(c.kl);
        this.notes.push(`key length ${c.kl} skipped: more than ${c.room} candidates (too ambiguous to list)`);
        return;
      }
      this.total += c.kept;
      this.perKeyLength.push([c.kl, c.kept]);
    }

    progress() {
      const c = this.cur;
      return {
        unit: this.i, units: this.units.length,
        keyLength: c ? c.kl : null, part: c ? c.done : 0, parts: c ? c.parts : 0,
        candidates: this.total + (c && !c.over ? c.kept : 0),
        seconds: (Date.now() - this.started) / 1000,
        heapMB: this.M.heapMB(),
      };
    }

    // The best so far (the key length being searched included), best first.
    result(top = this.opts.top) {
      const kls = this.perKeyLength.map(x => x[0]);
      if (this.cur && !this.cur.over) kls.push(this.cur.kl);
      let all = [];
      for (const kl of kls) all = all.concat(call(this.M.best(kl)));
      all.sort(better);
      all = all.slice(0, top);
      const described = call(this.M.describe(JSON.stringify(all.map(e => e[1]))));
      const c = this.cur && !this.cur.over ? this.cur : null;   // searched in part
      const perKeyLength = this.perKeyLength.slice();
      if (c) perKeyLength.push([c.kl, c.kept]);
      return {
        cipher: this.cipher,
        best: described.map((d, i) => Object.assign({rank: i + 1}, d)),
        perKeyLength,
        partial: c ? {keyLength: c.kl, parts: c.done, of: c.parts} : null,
        candidates: this.total + (c ? c.kept : 0),
        notes: this.notes.slice(),
        complete: this.done(),
        seconds: (Date.now() - this.started) / 1000,
        searchSeconds: this.ms / 1000,
        refined: this.refined,
        peakColumnsMB: this.peakColumnsMB,
        heapMB: this.M.heapMB(),
      };
    }
  }

  const api = {CrackRun, better};
  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  else root.VigenereEngine = api;
})(typeof self !== 'undefined' ? self : this);
