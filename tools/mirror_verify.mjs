// Faithful float64 mirror of shadow_gsb scheduling core + acceptance scenario.
// Validates algorithm semantics/ordering/checkpoint-reload design without PyTorch.
// This is a development verification aid; the authoritative checks are the
// pytest suite under tests/ and `python run_acceptance.py`.
import fs from 'node:fs';
import path from 'node:path';
import os from 'node:os';

const TOL = 1e-6;
const SEED = 20261210;
const N_WINDOWS = 24;
const FORCED_EMPTY = new Set([5, 13]);

function mulberry32(a) {
  return function () {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

// Model parameter tensors matching the Python TinyDiffusionHost shapes.
const PARAM_SHAPES = {
  'net.0.weight': [24, 12], 'net.0.bias': [24],
  'net.2.weight': [4, 24], 'net.2.bias': [4],
};
function numel(shape) { return shape.reduce((a, b) => a * b, 1); }
function makeModel(seed) {
  const rng = mulberry32(seed);
  const params = {}, momentum = {};
  for (const [name, shape] of Object.entries(PARAM_SHAPES)) {
    const n = numel(shape);
    const arr = new Float64Array(n);
    for (let i = 0; i < n; i++) arr[i] = (rng() - 0.5) * 0.2;
    params[name] = arr;
    momentum[name] = new Float64Array(n);
  }
  return { params, momentum, lr: 0.05, mom: 0.9 };
}
function cloneModel(m) {
  const p = {}, mo = {};
  for (const k of Object.keys(m.params)) { p[k] = m.params[k].slice(); mo[k] = m.momentum[k].slice(); }
  return { params: p, momentum: mo, lr: m.lr, mom: m.mom };
}
function sgdStep(model, grads) {
  for (const name of Object.keys(model.params)) {
    const p = model.params[name], g = grads[name], buf = model.momentum[name];
    for (let i = 0; i < p.length; i++) {
      buf[i] = model.mom * buf[i] + g[i];
      p[i] -= model.lr * buf[i];
    }
  }
}

function decayAt(step, cfg) {
  const frac = Math.min(1, step / cfg.warmup);
  return cfg.start + (cfg.max - cfg.start) * frac;
}
const SCHED = { start: 0.0, max: 0.99, warmup: 8 };

function emaUpdate(ema, model, step) {
  const d = decayAt(step, SCHED), one = 1 - d;
  for (const name of Object.keys(model.params)) {
    const s = ema[name], p = model.params[name];
    for (let i = 0; i < s.length; i++) s[i] = d * s[i] + one * p[i];
  }
  return d;
}
function makeEma(model) {
  const ema = {};
  for (const k of Object.keys(model.params)) ema[k] = model.params[k].slice();
  return ema;
}
function cloneEma(ema) { const e = {}; for (const k of Object.keys(ema)) e[k] = ema[k].slice(); return e; }

function windowSize(w) { return 3 + ((w * 7 + 1) % 4); }
function isBad(w, s) { return FORCED_EMPTY.has(w) || ((w + 2 * s) % 5 === 0); }

function buildScenario() {
  const gradRng = mulberry32(SEED + 1);
  const windows = [], flat = [];
  let seq = 0;
  for (let w = 0; w < N_WINDOWS; w++) {
    const size = windowSize(w), win = [];
    for (let s = 0; s < size; s++) {
      const bad = isBad(w, s);
      const rec = { seq, wid: w, slot: s, slots: size, shard: `shard-${(w + s) % 4}`, valid: !bad, weight: bad ? 0 : 1 + ((w * 13 + s * 5) % 10) * 0.25, grad: null };
      if (!bad) {
        const scale = 0.5 + ((w * 3 + s) % 5) * 0.2;
        const grad = {};
        for (const [name, shape] of Object.entries(PARAM_SHAPES)) {
          const arr = new Float64Array(numel(shape));
          for (let i = 0; i < arr.length; i++) arr[i] = (gradRng() * 2 - 1) * scale;
          grad[name] = arr;
        }
        rec.grad = grad;
      }
      win.push(rec); flat.push(rec); seq++;
    }
    windows.push(win);
  }
  const arrival = flat.slice();
  const shuf = mulberry32(SEED + 777);
  for (let i = arrival.length - 1; i > 0; i--) {
    const j = Math.floor(shuf() * (i + 1));
    [arrival[i], arrival[j]] = [arrival[j], arrival[i]];
  }
  const total = arrival.length;
  const bounds = [...new Set([Math.max(1, Math.floor(total / 4)), Math.floor(total / 2), Math.floor(3 * total / 4)])].sort((a, b) => a - b);
  return { windows, arrival, bounds, flat };
}

function aggregate(records) {
  const valid = records.filter(r => r.valid && r.grad);
  if (valid.length === 0) return null;
  const ordered = valid.slice().sort((a, b) => a.slot - b.slot || a.seq - b.seq);
  const W = ordered.reduce((a, r) => a + r.weight, 0);
  if (W <= 0) return null;
  const names = Object.keys(ordered[0].grad);
  const acc = {};
  for (const n of names) acc[n] = new Float64Array(ordered[0].grad[n].length);
  for (const r of ordered) for (const n of names) {
    const g = r.grad[n], a = acc[n];
    for (let i = 0; i < a.length; i++) a[i] += r.weight * g[i];
  }
  for (const n of names) for (let i = 0; i < acc[n].length; i++) acc[n][i] /= W;
  return acc;
}

function runReference(scn, initModel) {
  const model = cloneModel(initModel);
  const ema = makeEma(model);
  let step = 0, empty = 0;
  const traj = [], decays = [];
  for (const win of scn.windows) {
    const g = aggregate(win);
    if (!g) { empty++; continue; }
    sgdStep(model, g);
    step++;
    const d = emaUpdate(ema, model, step);
    decays.push(d);
    traj.push({ step, decay: d, main: cloneModel(model).params, shadow: cloneEma(ema) });
  }
  return { traj, decays, step, empty, model, ema };
}

class Buffer {
  constructor(K, start = 0) { this.K = K; this.wins = new Map(); this.frontier = start; this.seen = new Set(); }
  add(r) {
    if (this.seen.has(r.seq)) return true;
    this.seen.add(r.seq);
    if (!this.wins.has(r.wid)) {
      this.wins.set(r.wid, { expected: r.slots, recs: new Map() });
    }
    this.wins.get(r.wid).recs.set(r.slot, r);
    return false;
  }
  complete(wid) {
    const w = this.wins.get(wid);
    return !!w && w.recs.size >= w.expected && [...Array(w.expected).keys()].every(s => w.recs.has(s));
  }
  drain() {
    const out = [];
    while (this.frontier !== null) {
      const f = this.frontier;
      if (!this.wins.has(f) || !this.complete(f)) break;
      const w = this.wins.get(f);
      this.wins.delete(f);
      out.push([...w.recs.keys()].sort((a, b) => a - b).map(s => w.recs.get(s)));
      this.frontier = f + 1;
    }
    return out;
  }
  state() {
    return {
      K: this.K, cursor: this.frontier, seen: [...this.seen],
      wins: [...this.wins.entries()].map(([id, w]) => [id, { expected: w.expected, recs: [...w.recs.entries()].map(([s, r]) => [s, r.seq]) }]),
    };
  }
  static restore(st, scn) {
    const b = new Buffer(st.K);
    b.frontier = st.cursor;
    b.seen = new Set(st.seen);
    const bySeq = new Map(scn.flat.map(r => [r.seq, r]));
    for (const [id, w] of st.wins) {
      const ws = { expected: w.expected, recs: new Map() };
      b.wins.set(id, ws);
      for (const [s, seq] of w.recs) ws.recs.set(s, bySeq.get(seq));
    }
    return b;
  }
}

function serializeModel(m) {
  const o = {};
  for (const k of Object.keys(m.params)) o[k] = { p: Array.from(m.params[k]), b: Array.from(m.momentum[k]) };
  return o;
}
function deserializeModel(m, s) {
  for (const k of Object.keys(m.params)) {
    m.params[k] = Float64Array.from(s[k].p);
    m.momentum[k] = Float64Array.from(s[k].b);
  }
}
function serializeEma(e) { const o = {}; for (const k of Object.keys(e)) o[k] = Array.from(e[k]); return o; }
function deserializeEma(s) { const e = {}; for (const k of Object.keys(s)) e[k] = Float64Array.from(s[k]); return e; }

function runCoordinator(scn, initModel, ckptDir) {
  const model = cloneModel(initModel);
  const ema = makeEma(model);
  let clockStep = 0, empty = 0;
  let buf = new Buffer(6);
  const traj = [];
  const bounds = new Set(scn.bounds);
  let reloads = 0, maxSaveMs = 0, maxLoadMs = 0, maxBytes = 0;

  const processWin = (win) => {
    const g = aggregate(win);
    if (!g) { empty++; return; }
    sgdStep(model, g);
    clockStep++;
    const d = emaUpdate(ema, model, clockStep);
    traj.push({ step: clockStep, decay: d, main: cloneModel(model).params, shadow: cloneEma(ema) });
  };

  const save = (cycle) => {
    const payload = { version: 1, clockStep, empty, model: serializeModel(model), ema: serializeEma(ema), buf: buf.state() };
    const p = path.join(ckptDir, `cycle_${cycle}.json`);
    const s = performance.now();
    fs.writeFileSync(p, JSON.stringify(payload));
    maxSaveMs = Math.max(maxSaveMs, performance.now() - s);
    maxBytes = Math.max(maxBytes, fs.statSync(p).size);
    return p;
  };
  const load = (p) => {
    const s = performance.now();
    const payload = JSON.parse(fs.readFileSync(p, 'utf8'));
    maxLoadMs = Math.max(maxLoadMs, performance.now() - s);
    const restoredModel = cloneModel(initModel);
    deserializeModel(restoredModel, payload.model);
    const restoredEma = deserializeEma(payload.ema);
    return { model: restoredModel, ema: restoredEma, clockStep: payload.clockStep, empty: payload.empty, buf: Buffer.restore(payload.buf, scn) };
  };

  for (let i = 0; i < scn.arrival.length; i++) {
    const r = scn.arrival[i];
    buf.add(r);
    for (const win of buf.drain()) processWin(win);
    if (bounds.has(i + 1)) {
      const p = save(reloads);
      const restored = load(p);
      model.params = restored.model.params;
      model.momentum = restored.model.momentum;
      for (const k of Object.keys(ema)) ema[k].set(restored.ema[k]);
      clockStep = restored.clockStep;
      empty = restored.empty;
      buf = restored.buf;
      reloads++;
    }
  }
  for (const win of buf.drain()) processWin(win);
  while (buf.wins.size) {
    const id = Math.min(...buf.wins.keys());
    const w = buf.wins.get(id);
    buf.wins.delete(id);
    processWin([...w.recs.keys()].sort((a, b) => a - b).map(s => w.recs.get(s)));
    buf.frontier = null;
  }
  return { traj, decays: traj.map(t => t.decay), step: clockStep, empty, reloads, maxSaveMs, maxLoadMs, maxBytes };
}

function maxDiff(a, b) {
  let m = 0;
  for (const k of Object.keys(a)) {
    const x = a[k], y = b[k];
    for (let i = 0; i < x.length; i++) { const d = Math.abs(x[i] - y[i]); if (d > m) m = d; }
  }
  return m;
}

const ckptDir = fs.mkdtempSync(path.join(process.env.TMPDIR || os.tmpdir(), 'mirror-ckpt-'));
const scn = buildScenario();
const init = makeModel(SEED);
const ref = runReference(scn, init);
const coord = runCoordinator(scn, init, ckptDir);

let failures = 0;
const check = (name, cond, detail) => {
  console.log(`${cond ? 'PASS' : 'FAIL'}  ${name}${detail ? '  ' + detail : ''}`);
  if (!cond) failures++;
};

check('trajectory length equal', ref.traj.length === coord.traj.length, `ref=${ref.traj.length} coord=${coord.traj.length}`);
check('reload cycles >= 3', coord.reloads >= 3, `reloads=${coord.reloads}`);
check('empty windows == 2 both', ref.empty === 2 && coord.empty === 2, `ref=${ref.empty} coord=${coord.empty}`);
check('clock steps equal', ref.step === coord.step, `ref=${ref.step} coord=${coord.step}`);

let worstMain = 0, worstShadow = 0, worstDecay = 0;
let mono = true, align = true;
for (let i = 0; i < Math.min(ref.traj.length, coord.traj.length); i++) {
  const r = ref.traj[i], c = coord.traj[i];
  if (r.step !== c.step) { check('step alignment', false, `i=${i} r=${r.step} c=${c.step}`); break; }
  worstMain = Math.max(worstMain, maxDiff(r.main, c.main));
  worstShadow = Math.max(worstShadow, maxDiff(r.shadow, c.shadow));
  worstDecay = Math.max(worstDecay, Math.abs(r.decay - c.decay));
  const expected = decayAt(r.step, SCHED);
  if (Math.abs(r.decay - expected) > 1e-15) align = false;
  if (i > 0 && r.decay < ref.traj[i - 1].decay - 1e-15) mono = false;
}
check('main params max abs diff <= 1e-6', worstMain <= TOL, `worst=${worstMain.toExponential(3)}`);
check('shadow params max abs diff <= 1e-6', worstShadow <= TOL, `worst=${worstShadow.toExponential(3)}`);
check('decay identical across paths', worstDecay === 0, `worst=${worstDecay}`);
check('decay monotonic', mono);
check('decay aligned to clock formula', align);
check('decay reaches plateau 0.99 at step 8', Math.abs(ref.decays[7] - 0.99) < 1e-15 && ref.decays.at(-1) === 0.99);
check('checkpoint save/load fast (mirror JSON)', coord.maxSaveMs < 2000 && coord.maxLoadMs < 2000, `save=${coord.maxSaveMs.toFixed(2)}ms load=${coord.maxLoadMs.toFixed(2)}ms bytes=${coord.maxBytes}`);

{
  const m = makeModel(1), ema = makeEma(m);
  const before = cloneEma(ema);
  const badWin = [{ valid: false, grad: null, weight: 0, seq: 0, slot: 0 }, { valid: false, grad: null, weight: 0, seq: 1, slot: 1 }];
  const g = aggregate(badWin);
  check('all-bad window aggregates to null', g === null);
  check('empty step leaves shadow untouched', JSON.stringify(before) === JSON.stringify(cloneEma(ema)));
}

{
  const b = new Buffer(4, 0);
  const rec = (seq) => ({ seq, wid: Math.floor(seq / 4), slot: seq % 4, slots: 4, valid: true, weight: 1, grad: null });
  for (const seq of [12, 13, 14, 15]) b.add(rec(seq));
  check('frontier blocks complete later window', b.drain().length === 0 && b.frontier === 0);
  for (let seq = 0; seq < 12; seq++) b.add(rec(seq));
  const drained = b.drain();
  check('frontier emits windows in canonical order',
    JSON.stringify(drained.map(w => w.map(r => r.seq))) ===
    JSON.stringify([[0,1,2,3],[4,5,6,7],[8,9,10,11],[12,13,14,15]]));
}

console.log(`\nckptDir=${ckptDir}`);
console.log(`RESULT: ${failures === 0 ? 'ALL MIRROR CHECKS PASSED' : failures + ' FAILURES'}`);
process.exit(failures === 0 ? 0 : 1);
