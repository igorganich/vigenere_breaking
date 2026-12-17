// Optional GPT-2 re-ranking of the search's best candidates, in the browser.
//
// GPT-2 reads each candidate as a sentence ("I am told to go and see it by four.") and the
// shortlist is reordered by  log P_GPT-2(sentence) - key length * ln A,  ties by trigram rank,
// as `bin/vigenere crack` does.  The candidates past the shortlist keep the trigram order.
//
// Three model files (wasm/make_gpt2_models.sh), chosen by the device:
//   full   float32, the same scores as the desktop tool     about 500 MB
//   16bit  scores within 0.01 nats: only near-ties swap      about 250 MB
//   light  scores within about 1 nat: close ones can swap    about 170 MB
// The file is downloaded once and kept in the browser's Cache (secure pages: HTTPS or
// localhost); every worker (gpt2_worker.js) holds its own copy of the model.
//
//   const panel = new VigenereRerank.Panel(element, {base: '../../models', beforeStart, onDone});
//   panel.setResult(searchResult, 'en');      // a result of WorkerPool.crack
(function (root) {
  'use strict';

  const CACHE = 'vigenere-gpt2-v1';
  const GPT2_DIRS = {en: 'gpt2', de: 'gpt2-de', uk: 'gpt2-uk'};
  const MODELS = {
    full:    {file: 'gpt2-full.bin', label: 'Full (float32)', downloadMB: 499, workerMB: 660,
              note: 'The same scores as the desktop tool.'},
    '16bit': {file: 'gpt2-16bit.bin', label: '16-bit', downloadMB: 253, workerMB: 370,
              note: 'Scores within 0.01 nats of the full model: only candidates that close (in effect ties) can swap.'},
    light:   {file: 'gpt2-light.bin', label: 'Light (8-bit)', downloadMB: 168, workerMB: 250,
              note: 'Scores within about 1 nat of the full model: candidates that close can swap.'},
  };
  const SHORTLISTS = [1000, 2000, 5000, 10000, 20000];
  const BUDGET_S = 180;           // a suggested shortlist takes about this long, but is at least 1,000
  const CHUNK = 32;               // sentences per request to a worker
  const PART = 64 << 20;          // bytes per Cache entry of a model

  function device() {
    return {cores: navigator.hardwareConcurrency || 2, mem: navigator.deviceMemory || 0,
            mobile: /Android|iPhone|iPad|Mobile/i.test(navigator.userAgent)};
  }

  // Workers for a model: like the search (pool.js autoWorkers), with the model's memory.
  function workersFor(model) {
    const {cores, mem, mobile} = device();
    const budget = mem ? mem * 1024 * 0.25 : (mobile ? 600 : 2048);
    let n = mobile ? Math.floor(cores / 2) : cores - 1;
    n = Math.min(n, Math.floor(budget / MODELS[model].workerMB));
    return Math.max(1, Math.min(n, 16));
  }

  // Time per sentence on one worker before any is measured: 160 ms on a desktop in WebAssembly,
  // 155 ms on an 8-core Android phone; a little more for slower phones.
  function priorMs() { return device().mobile ? 200 : 160; }

  function shortlistFor(workers, ms, available) {
    let best = SHORTLISTS[0];
    for (const s of SHORTLISTS) if (s * ms / workers / 1000 <= BUDGET_S) best = s;
    return Math.max(1, Math.min(best, available));
  }

  // The suggestion for this device: the full model where the browser reports 8 GB (its most;
  // phones included: an 8-core Android phone ran it on 3 workers, 1.8 GB in all) or on a desktop
  // with 8+ cores that does not tell, 16-bit at 4 GB and where memory is unknown, light below.
  function suggest(available) {
    const {cores, mem, mobile} = device();
    let model;
    if (mem) model = mem >= 8 ? 'full' : mem >= 4 ? '16bit' : 'light';
    else model = !mobile && cores >= 8 ? 'full' : '16bit';
    const workers = workersFor(model);
    const shortlist = shortlistFor(workers, priorMs(), available);
    return {model, workers, shortlist, seconds: shortlist * priorMs() / workers / 1000};
  }

  // ── Workers ────────────────────────────────────────────────────────────────

  class Gpt2Pool {
    constructor(n, url = 'gpt2_worker.js') {
      this.workers = [];
      for (let i = 0; i < n; i++) {
        const w = {worker: new Worker(url), next: 0, waiting: new Map(), heapMB: 0};
        w.worker.onmessage = (e) => {
          const m = e.data, p = w.waiting.get(m.id);
          if (!p) return;
          w.waiting.delete(m.id);
          if (m.error) p.reject(new Error(m.error)); else p.resolve(m);
        };
        w.worker.onerror = (e) => {
          for (const p of w.waiting.values()) p.reject(new Error(e.message || 'GPT-2 worker failed (out of memory?)'));
          w.waiting.clear();
        };
        this.workers.push(w);
      }
      this.cancelled = false;
    }

    call(w, msg) {
      return new Promise((resolve, reject) => {
        const id = ++w.next;
        w.waiting.set(id, {resolve, reject});
        w.worker.postMessage(Object.assign({id}, msg));
      });
    }

    terminate() { for (const w of this.workers) w.worker.terminate(); }
    cancel() { this.cancelled = true; }
    heapMB() { return this.workers.reduce((s, w) => s + w.heapMB, 0); }

    // Make the model file available to the workers: in the Cache, in pieces of 64 MB, url?part=0, 1, ... (one
    // large entry fails in some browsers), downloaded once and kept across visits; or, where
    // there is no Cache (plain HTTP) or no room in it, as a Blob for this visit.
    static async fetchModel(url, onProgress = () => {}) {
      const download = async () => {
        const res = await fetch(url, {cache: 'no-store'});
        if (!res.ok) throw new Error(`cannot fetch ${url} (${res.status})`);
        return [res.body.getReader(), +res.headers.get('Content-Length') || 0];
      };
      if (self.caches) {
        let cache = null, parts = 0;
        try {
          cache = await caches.open(CACHE);
          const manifest = await cache.match(url + '?manifest');
          if (manifest) {
            const m = await manifest.json();
            const have = await Promise.all(Array.from({length: m.parts}, (_, i) => cache.match(`${url}?part=${i}`)));
            if (have.every(Boolean)) return {url, cache: CACHE, parts: m.parts, size: m.size, cached: true};
          }
          const [reader, total] = await download();
          let piece = [], pieceBytes = 0, got = 0;
          const flush = async () => {
            await cache.put(`${url}?part=${parts}`, new Response(new Blob(piece)));
            parts++; piece = []; pieceBytes = 0;
          };
          for (;;) {
            const {done, value} = await reader.read();
            if (done) break;
            piece.push(value); pieceBytes += value.length; got += value.length;
            onProgress(got, total);
            if (pieceBytes >= PART) await flush();
          }
          if (pieceBytes) await flush();
          await cache.put(url + '?manifest', new Response(JSON.stringify({size: got, parts})));
          return {url, cache: CACHE, parts, size: got, cached: false};
        } catch (e) {
          // No room (or no Cache in this browser mode): drop what was stored, keep it for this visit.
          if (cache) for (let i = 0; i <= parts; i++) await cache.delete(`${url}?part=${i}`).catch(() => {});
        }
      }
      const [reader, total] = await download();
      const chunks = [];
      let got = 0;
      for (;;) {
        const {done, value} = await reader.read();
        if (done) break;
        chunks.push(value); got += value.length;
        onProgress(got, total);
      }
      return {url: URL.createObjectURL(new Blob(chunks)), cache: null, cached: false, blob: true};
    }

    async load(source) {
      const out = await Promise.all(this.workers.map(w => this.call(w, {type: 'load', url: source.url, cache: source.cache,
                                                                         parts: source.parts, size: source.size})
        .then(r => { w.heapMB = r.heapMB; return r; })));
      return {seconds: Math.max(...out.map(r => r.ms)) / 1000, heapMB: this.heapMB()};
    }

    // log P of each text, in chunks over the workers; stops early on cancel() (missing: undefined).
    async score(texts, onProgress = () => {}) {
      this.cancelled = false;
      const lp = new Array(texts.length);
      const started = performance.now();
      let next = 0, done = 0, workMs = 0;
      const work = async (w) => {
        while (next < texts.length && !this.cancelled) {
          const i = next;
          next = Math.min(texts.length, next + CHUNK);
          const r = await this.call(w, {type: 'score', texts: texts.slice(i, next)});
          w.heapMB = r.heapMB;
          r.lp.forEach((v, k) => { lp[i + k] = v; });
          done += r.lp.length;
          workMs += r.ms;
          const seconds = (performance.now() - started) / 1000;
          onProgress({done, total: texts.length, seconds, msPerSentence: workMs / done,
                      eta: seconds / done * (texts.length - done), heapMB: this.heapMB()});
        }
      };
      await Promise.all(this.workers.map(work));
      return {lp, done, seconds: (performance.now() - started) / 1000,
              msPerSentence: done ? workMs / done : 0, cancelled: this.cancelled};
    }
  }

  // The candidates in the new order: the scored ones by GPT-2 score (ties by trigram rank),
  // then the others in trigram order.
  function rerank(cands, lp, alphabet) {
    const lnA = Math.log(alphabet);
    const out = cands.map((c, i) => Object.assign({}, c, {trigramRank: c.rank, lp: lp[i],
      gpt2: lp[i] == null ? null : lp[i] - c.keyLength * lnA}));
    out.sort((a, b) => {
      if ((a.gpt2 == null) !== (b.gpt2 == null)) return a.gpt2 == null ? 1 : -1;
      if (a.gpt2 != null && a.gpt2 !== b.gpt2) return b.gpt2 - a.gpt2;
      return a.trigramRank - b.trigramRank;
    });
    out.forEach((c, i) => { c.rank = i + 1; });
    return out;
  }

  // ── Panel ──────────────────────────────────────────────────────────────────

  const CSS = `
  .rr h2 { font-size: 16px; margin: 0 0 4px; }
  .rr h2 span { font-weight: 400; color: var(--muted); font-size: 14px; }
  .rr p { margin: 6px 0; font-size: 14px; }
  .rr .muted { color: var(--muted); font-size: 13px; }
  .rr .rr-row { display: flex; flex-wrap: wrap; gap: 10px; align-items: end; margin-top: 10px; }
  .rr label { display: flex; flex-direction: column; gap: 4px; font-size: 12px; color: var(--muted); }
  .rr select, .rr input { font: inherit; color: var(--text); background: var(--bg); border: 1px solid var(--line);
                          border-radius: 6px; padding: 7px 8px; }
  .rr input { width: 90px; }
  .rr .rr-status { font-size: 13px; color: var(--muted); min-height: 1.4em; margin-top: 6px; }
  .rr .rr-status.err { color: var(--bad); }
  .rr .rr-wrap { overflow-x: auto; margin-top: 8px; }
  .rr table { border-collapse: collapse; width: 100%; font-size: 14px; }
  .rr th, .rr td { text-align: left; padding: 5px 8px; border-bottom: 1px solid var(--line); white-space: nowrap; }
  .rr th { font-size: 12px; color: var(--muted); font-weight: 500; }
  .rr td.num { text-align: right; font-variant-numeric: tabular-nums; }
  .rr td.mono { font-family: ui-monospace, SFMono-Regular, Menlo, monospace; }
  .rr tr.mark td { color: var(--good); font-weight: 600; }`;

  const esc = (s) => String(s).replace(/[&<>"]/g, c => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;'})[c]);
  const fmt = (n) => Number(n).toLocaleString('en-US');
  const fmtTime = (s) => s < 90 ? `${Math.max(1, Math.round(s))} s` : `${Math.round(s / 60)} min`;

  class Panel {
    // opts: base (URL of the models/ folder), beforeStart() (free the search's memory),
    // onDone({list, ...}) after a run, mark(candidate) to highlight rows, rows (shown, 20).
    constructor(el, opts = {}) {
      this.el = el;
      this.opts = Object.assign({base: '../../models', rows: 20, beforeStart: async () => {}, onDone: () => {},
                                 mark: () => false}, opts);
      this.pool = null;
      this.running = false;
      if (!document.getElementById('rr-css')) {
        const s = document.createElement('style');
        s.id = 'rr-css'; s.textContent = CSS;
        document.head.appendChild(s);
      }
      el.classList.add('rr');
      el.innerHTML = `
        <h2>Re-rank with GPT-2 <span>(optional)</span></h2>
        <p class="muted">GPT-2 reads the best candidates as sentences and reorders them by how much sense they make.
          The model is downloaded once and kept by the browser.</p>
        <p class="rr-suggest"></p>
        <div class="rr-row">
          <label>Model <select class="rr-model">${Object.entries(MODELS).map(([k, m]) =>
            `<option value="${k}">${m.label}, ${m.downloadMB} MB</option>`).join('')}</select></label>
          <label>Workers <input class="rr-workers" type="number" min="1" max="16" inputmode="numeric"></label>
          <label>Best <input class="rr-short" type="number" min="1" inputmode="numeric"></label>
          <button class="primary rr-start">Re-rank</button>
          <button class="rr-stop" disabled>Stop</button>
        </div>
        <p class="muted rr-note"></p>
        <div class="bar"><div class="rr-bar"></div></div>
        <div class="rr-status"></div>
        <div class="rr-wrap"></div>`;
      this.$ = (c) => el.querySelector('.' + c);
      this.$('rr-model').onchange = () => { this.$('rr-workers').value = workersFor(this.$('rr-model').value); this.update(); };
      this.$('rr-workers').oninput = () => this.update();
      this.$('rr-short').oninput = () => this.update();
      this.$('rr-start').onclick = () => this.start();
      this.$('rr-stop').onclick = () => { if (this.pool) this.pool.cancel(); this.status('Stopping after the sentences being read…'); };
      el.hidden = true;
    }

    status(msg, err) { const s = this.$('rr-status'); s.textContent = msg; s.className = 'rr-status' + (err ? ' err' : ''); }

    // A finished search: its best candidates (with sentence and keyLength) and alphabet size.
    async setResult(result, lang) {
      this.result = result;
      this.lang = lang;
      this.el.hidden = !result || !result.best.length;
      if (this.el.hidden) return;
      this.$('rr-wrap').innerHTML = '';
      this.$('rr-bar').style.width = '0';
      this.status('');
      const s = suggest(result.best.length);
      this.$('rr-model').value = s.model;
      this.$('rr-workers').value = s.workers;
      this.$('rr-short').value = s.shortlist;
      this.$('rr-short').max = result.best.length;
      this.$('rr-suggest').textContent = `Suggested for this device: the ${MODELS[s.model].label.toLowerCase()} model, ` +
        `${s.workers} worker(s), the best ${fmt(s.shortlist)} (about ${fmtTime(s.seconds)} after the download).` +
        (result.best.length < SHORTLISTS[SHORTLISTS.length - 1] ? ` The search kept the best ${fmt(result.best.length)}.` : '');
      this.update();
      const dir = GPT2_DIRS[lang];
      const ok = dir && await fetch(`${this.opts.base}/${dir}/web/${MODELS['16bit'].file}`, {method: 'HEAD'})
        .then(r => r.ok, () => false);
      this.$('rr-start').disabled = !ok;
      if (!ok) this.status(`No GPT-2 model for this language on this server (wasm/make_gpt2_models.sh writes them).`, true);
    }

    update() {
      const m = MODELS[this.$('rr-model').value];
      const n = Math.max(1, +this.$('rr-workers').value || 1), k = Math.max(1, +this.$('rr-short').value || 1);
      this.$('rr-note').textContent = `${m.note} About ${fmt(m.workerMB * n)} MB of memory for ${n} worker(s); ` +
        `the best ${fmt(Math.min(k, this.result ? this.result.best.length : k))} take about ${fmtTime(k * priorMs() / n / 1000)}.`;
    }

    busy(b) {
      this.running = b;
      for (const c of ['rr-start', 'rr-model', 'rr-workers', 'rr-short']) this.$(c).disabled = b;
      this.$('rr-stop').disabled = !b;
    }

    async start() {
      if (this.running || !this.result) return;
      const model = this.$('rr-model').value, m = MODELS[model];
      const n = Math.max(1, +this.$('rr-workers').value || 1);
      const k = Math.max(1, Math.min(+this.$('rr-short').value || 1, this.result.best.length));
      const cands = this.result.best.slice(0, k);
      const url = new URL(`${this.opts.base}/${GPT2_DIRS[this.lang]}/web/${m.file}`, location.href).href;
      const info = {model, workers: n, shortlist: k};
      this.busy(true);
      this.$('rr-wrap').innerHTML = '';
      this.$('rr-bar').style.width = '0';
      try {
        await this.opts.beforeStart();
        this.status(`Getting the ${m.label.toLowerCase()} model…`);
        const t0 = performance.now();
        const source = await Gpt2Pool.fetchModel(url, (got, total) => {
          this.status(`Downloading the ${m.label.toLowerCase()} model: ${(got / 1e6).toFixed(0)}` +
                      (total ? ` of ${(total / 1e6).toFixed(0)} MB` : ' MB') + '…');
          if (total) this.$('rr-bar').style.width = (100 * got / total).toFixed(1) + '%';
        });
        info.downloadSeconds = (performance.now() - t0) / 1000;
        info.cached = source.cached;
        info.kept = !!source.cache;
        this.status(`Loading the model into ${n} worker(s)…`);
        this.$('rr-bar').style.width = '0';
        this.pool = new Gpt2Pool(n);
        const loaded = await this.pool.load(source);
        if (source.blob) URL.revokeObjectURL(source.url);
        info.loadSeconds = loaded.seconds;
        const r = await this.pool.score(cands.map(c => c.sentence), (p) => {
          this.$('rr-bar').style.width = (100 * p.done / p.total).toFixed(1) + '%';
          info.heapMB = Math.max(info.heapMB || 0, p.heapMB);
          this.status(`Read ${fmt(p.done)} of ${fmt(p.total)} sentences in ${fmtTime(p.seconds)}; ` +
                      `about ${fmtTime(p.eta)} left. ${p.heapMB.toFixed(0)} MB of memory.`);
        });
        Object.assign(info, {seconds: r.seconds, done: r.done, msPerSentence: r.msPerSentence, cancelled: r.cancelled});
        info.list = rerank(cands, r.lp, this.result.alphabet || 26).concat(this.result.best.slice(k).map((c, i) =>
          Object.assign({}, c, {trigramRank: c.rank, rank: k + i + 1, gpt2: null})));
        this.show(info);
        this.status((r.cancelled ? `Stopped: re-ranked the ${fmt(r.done)} sentences read` : `Re-ranked the best ${fmt(r.done)}`) +
                    ` in ${fmtTime(r.seconds)} (${r.msPerSentence.toFixed(0)} ms per sentence per worker, ` +
                    `${(info.heapMB || 0).toFixed(0)} MB).` + (source.cache ? '' : ' The model is not kept: this page is not secure (HTTPS).'));
        this.opts.onDone(info);
      } catch (e) {
        this.status('GPT-2: ' + (e.message || e), true);
        info.error = String(e.message || e);
        this.opts.onDone(info);
      } finally {
        if (this.pool) this.pool.terminate();      // frees the models' memory
        this.pool = null;
        this.busy(false);
      }
    }

    show(info) {
      const rows = info.list.slice(0, this.opts.rows).map(c =>
        `<tr class="${this.opts.mark(c) ? 'mark' : ''}"><td class="num">${c.rank}</td><td class="mono">${esc(c.key)}</td>` +
        `<td>${esc(c.sentence)}</td><td class="num">${c.gpt2 == null ? '–' : c.gpt2.toFixed(2)}</td>` +
        `<td class="num">${c.trigramRank}</td></tr>`).join('');
      this.$('rr-wrap').innerHTML = `<table><thead><tr><th>#</th><th>Key</th><th>Sentence</th>` +
        `<th style="text-align:right">GPT-2 score</th><th style="text-align:right">Trigram #</th></tr></thead><tbody>${rows}</tbody></table>`;
    }
  }

  root.VigenereRerank = {Panel, Gpt2Pool, MODELS, suggest, workersFor, rerank};
})(self);
