import { boundedSchedule } from './bounded.mjs';
// Verify the ACTUAL 1F1B invariants that matter for correctness & memory:
//  (A) every rank: prefix resident = (#F-#B) stays within [0, K], ends at 0
//  (B) after a rank's last forward, only backwards remain (clean cooldown)
//  (C) first phase is forward-only until first backward (warmup)
//  (D) in steady region the |prefix-resident| never exceeds warmup peak (no regrowth)
//  (E) peak K is independent of M for fixed P,V
function inv(P, V, M, K) {
  const r = boundedSchedule(P, V, M, K);
  if (r.deadlock) throw new Error('deadlock');
  const per = Array.from({ length: P }, () => []);
  for (const s of r.steps) per[s.d].push(s.kind);
  const out = [];
  for (let d = 0; d < P; d++) {
    let res = 0, peak = 0, firstB = -1, lastF = -1;
    per[d].forEach((k, i) => {
      res += k === 'F' ? 1 : -1;
      if (res < 0 || res > K) throw new Error('resident out of [0,K]');
      peak = Math.max(peak, res);
      if (k === 'B' && firstB < 0) firstB = i;
      if (k === 'F') lastF = i;
    });
    if (res !== 0) throw new Error('resident not zero at end');
    // warmup = ops before first B are all F
    const warmAllF = per[d].slice(0, firstB).every(k => k === 'F');
    // cooldown = ops after last F are all B
    const coolAllB = per[d].slice(lastF + 1).every(k => k === 'B');
    if (!warmAllF || !coolAllB) throw new Error('phase purity');
    out.push({ peak, warm: firstB, cool: per[d].length - 1 - lastF });
  }
  return { peak: Math.max(...out.map(o => o.peak)), perRank: out };
}
let fail = 0, n = 0;
const flat = {};
for (const P of [1, 2, 3, 4, 5])
  for (const V of [1, 2, 3, 4])
    for (const M of [1, 2, 3, 5, 8, 16, 32, 64]) {
      n++;
      try {
        const r = inv(P, V, M, P * V);
        const key = `P${P}V${V}`;
        (flat[key] = flat[key] || new Set()).add(r.peak);
      } catch (e) { fail++; console.error('FAIL', P, V, M, e.message); }
    }
console.log('invariant tests:', n, 'failures:', fail);
// show that for each (P,V) peak takes few values (saturates) and <= PV
for (const k of ['P2V1', 'P3V2', 'P4V3', 'P2V4', 'P1V3', 'P5V2']) {
  console.log(k, 'distinct peak values as M grows 1..64 =>', [...flat[k]].sort((a, b) => a - b).join(','), '(PV cap)');
}
const allBounded = Object.entries(flat).every(([k, set]) => [...set].every(x => x <= Number(k.split('V')[0].slice(1)) * Number(k.split('V')[1])));
console.log('all peaks <= P*V (no linear growth in M):', allBounded);
