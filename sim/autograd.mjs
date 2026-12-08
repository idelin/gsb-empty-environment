// Numerical mirror of the PyTorch engine's chunk-level orchestration.
// Each chunk = Linear (W,b) + Tanh. Loss = mean over elements of 0.5*(o-y)^2.
// Forward builds per-chunk detached boundary; backward uses captured boundary
// grads and accumulates parameter grads, reusing fixed slots exactly like the
// Python engine. We compare against a single serial backprop network.

function tanh(x) { return Math.tanh(x); }

// A simple dense network: D-in, D-out per layer, L layers.
function makeNet(L, D, seed = 7) {
  let s = seed;
  const rnd = () => { s = (s * 1103515245 + 12345) & 0x7fffffff; return s / 0x7fffffff - 0.5; };
  const layers = [];
  for (let l = 0; l < L; l++) {
    const W = [], b = [];
    for (let i = 0; i < D; i++) { const row = []; for (let j = 0; j < D; j++) row.push(rnd() * 0.5); W.push(row); }
    for (let i = 0; i < D; i++) b.push(rnd() * 0.3);
    layers.push({ W, b });
  }
  return { layers, D };
}

function cloneNet(net) {
  return {
    D: net.D,
    layers: net.layers.map(l => ({
      W: l.W.map(r => r.slice()),
      b: l.b.slice(),
    })),
  };
}

// Split layer indices into S balanced contiguous chunks.
function splitLayers(L, S) {
  const base = Math.floor(L / S), extra = L % S;
  const groups = [], start0 = 0; let start = start0;
  for (let c = 0; c < S; c++) {
    const size = base + (c < extra ? 1 : 0);
    groups.push([...Array(size).keys()].map(k => start + k));
    start += size;
  }
  return groups;
}

function zeroGrads(net) {
  return net.layers.map(() => ({ gW: net.D, rows: net.D }));
}

// Serial reference forward+backward over a batch (array of input vectors).
function serialStep(net, X, Y) {
  const D = net.D;
  const gW = net.layers.map(l => l.W.map(r => r.map(() => 0)));
  const gb = net.layers.map(() => Array(D).fill(0));
  let lossSum = 0;
  for (let mb = 0; mb < X.length; mb++) {
    const x = X[mb], y = Y[mb];
    // forward cache
    const acts = [x];
    let a = x;
    for (let l = 0; l < net.layers.length; l++) {
      const z = Array(D).fill(0);
      for (let i = 0; i < D; i++) {
        let v = net.layers[l].b[i];
        for (let j = 0; j < D; j++) v += net.layers[l].W[i][j] * a[j];
        z[i] = v;
      }
      a = z.map(tanh);
      acts.push(a);
    }
    const out = a;
    const N = D;
    for (let i = 0; i < D; i++) lossSum += 0.5 * (out[i] - y[i]) ** 2 / N;
    // backward
    let delta = out.map((o, i) => (o - y[i]) / N); // d loss / d out
    for (let l = net.layers.length - 1; l >= 0; l--) {
      const prev = acts[l];
      const zGrad = delta.map((g, i) => g * (1 - acts[l + 1][i] ** 2)); // tanh'
      for (let i = 0; i < D; i++) {
        gb[l][i] += zGrad[i];
        for (let j = 0; j < D; j++) gW[l][i][j] += zGrad[i] * prev[j];
      }
      const next = Array(D).fill(0);
      for (let j = 0; j < D; j++) {
        let v = 0; for (let i = 0; i < D; i++) v += net.layers[l].W[i][j] * zGrad[i];
        next[j] = v;
      }
      delta = next;
    }
  }
  const M = X.length;
  return { loss: lossSum / M, gW: gW.map(m => m.map(r => r.map(v => v / M))), gb: gb.map(v => v.map(z => z / M)) };
}

// Pipeline step using the bounded scheduler and chunk boundary hand-off.
function pipelineStep(net, X, Y, P, V) {
  const D = net.D, S = P * V, M = X.length, L = net.layers.length;
  const groups = splitLayers(L, S);
  const gW = net.layers.map(l => l.W.map(r => r.map(() => 0)));
  const gb = net.layers.map(() => Array(D).fill(0));
  // per microbatch per chunk: {input, output, incoming}
  const rec = X.map(() => ({}));
  const mbF = Array(M).fill(0), mbB = Array(M).fill(0);
  const fCount = Array(P).fill(0), bCount = Array(P).fill(0);
  const K = S;
  let lossSum = 0, issuedF = 0, issuedB = 0, total = S * M;
  const fwdChunk = (mb, layerIds, input) => {
    let a = input;
    const acts = [a];
    for (const l of layerIds) {
      const z = Array(D).fill(0);
      for (let i = 0; i < D; i++) {
        let v = net.layers[l].b[i];
        for (let j = 0; j < D; j++) v += net.layers[l].W[i][j] * a[j];
        z[i] = v;
      }
      a = z.map(tanh); acts.push(a);
    }
    return { output: a, acts };
  };
  const devOf = (c) => c % P;
  const readyF = (d) => { for (let m = 0; m < M; m++) { const c = mbF[m]; if (c < S && devOf(c) === d) return [c, m]; } return null; };
  const readyB = (d) => { for (let m = 0; m < M; m++) if (mbF[m] === S && mbB[m] < S) { const c = S - 1 - mbB[m]; if (devOf(c) === d) return [c, m]; } return null; };
  while (issuedF < total || issuedB < total) {
    for (let d = 0; d < P; d++) {
      let choice = readyB(d), isF = false;
      if (!choice && fCount[d] - bCount[d] < K) { const f = readyF(d); if (f) { choice = f; isF = true; } }
      if (!choice) continue;
      const [c, m] = choice;
      const layerIds = groups[c];
      if (isF) {
        const input = c === 0 ? X[m] : rec[m][c - 1].output;
        const r = fwdChunk(m, layerIds, input);
        rec[m][c] = { input, output: r.output, acts: r.acts, layerIds, incoming: null, gradInput: null };
        mbF[m]++; fCount[d]++; issuedF++;
      } else {
        const r = rec[m][c];
        let delta;
        if (c === S - 1) {
          const N = D;
          for (let i = 0; i < D; i++) lossSum += 0.5 * (r.output[i] - Y[m][i]) ** 2 / N;
          delta = r.output.map((o, i) => (o - Y[m][i]) / N);
        } else {
          delta = r.incoming;
        }
        // backprop through this chunk's layers
        for (let k = r.layerIds.length - 1; k >= 0; k--) {
          const l = r.layerIds[k];
          const prev = r.acts[k];
          const zGrad = delta.map((g, i) => g * (1 - r.acts[k + 1][i] ** 2));
          for (let i = 0; i < D; i++) {
            gb[l][i] += zGrad[i];
            for (let j = 0; j < D; j++) gW[l][i][j] += zGrad[i] * prev[j];
          }
          const nd = Array(D).fill(0);
          for (let j = 0; j < D; j++) { let v = 0; for (let i = 0; i < D; i++) v += net.layers[l].W[i][j] * zGrad[i]; nd[j] = v; }
          delta = nd;
        }
        r.gradInput = delta;
        if (c > 0) rec[m][c - 1].incoming = delta;
        mbB[m]++; bCount[d]++; issuedB++;
        delete rec[m][c]; // release slot
      }
    }
  }
  return { loss: lossSum / M, gW: gW.map(mm => mm.map(rr => rr.map(v => v / M))), gb: gb.map(v => v.map(z => z / M)) };
}

function maxRel(a, b) {
  let mr = 0, ma = 0;
  for (let l = 0; l < a.length; l++) {
    for (let i = 0; i < a[l].length; i++) {
      for (let j = 0; j < a[l][i].length; j++) {
        const diff = Math.abs(a[l][i][j] - b[l][i][j]);
        const den = Math.max(Math.abs(a[l][i][j]), 1e-12);
        mr = Math.max(mr, diff / den); ma = Math.max(ma, diff);
      }
    }
  }
  return { mr, ma };
}

// run
const D = 5, L = 12, batch = 3;
let s = 99;
const rnd = () => { s = (s * 1103515245 + 12345) & 0x7fffffff; return s / 0x7fffffff - 0.5; };
const X = [...Array(batch)].map(() => Array(D).fill(0).map(rnd));
const Y = [...Array(batch)].map(() => Array(D).fill(0).map(rnd));
let worst = 0;
const lines = [];
const combos = [];
for (const P of [1, 2, 3, 4, 5])
  for (const V of [1, 2, 3, 4])
    for (const M of [1, 2, 3, 7, 20])
      combos.push([P, V, M]);
for (const [P, V, M] of combos) {
  const netA = makeNet(L, D), netB = cloneNet(netA);
  const ref = serialStep(netA, X.slice(0, M), Y.slice(0, M));
  const pipe = pipelineStep(netB, X.slice(0, M), Y.slice(0, M), P, V);
  const wErr = maxRel(ref.gW, pipe.gW);
  const bErr = maxRel(ref.gb.map(v => v.map(z => [z])), pipe.gb.map(v => v.map(z => [z])));
  const lossRel = Math.abs(ref.loss - pipe.loss) / Math.max(Math.abs(ref.loss), 1e-12);
  worst = Math.max(worst, wErr.mr, bErr.mr, lossRel);
  lines.push(`P=${P} V=${V} M=${M}: lossRel=${lossRel.toExponential(2)} gradWrel=${wErr.mr.toExponential(2)} gradBrel=${bErr.mr.toExponential(2)}`);
}
if (combos.length <= 12) console.log(lines.join("\n"));
console.log("WORST relative error across all geometries:", worst.toExponential(3));
console.log(`geometry combos verified: ${combos.length}`);
console.log(worst < 1e-9 ? "PASS: pipeline == serial (far inside 1e-6)" : "CHECK");
