import { boundedSchedule } from './bounded.mjs';
function check(P, V, M, K) {
  const r = boundedSchedule(P, V, M, K);
  if (r.deadlock) return { ok: false, reason: 'deadlock' };
  const { steps, S, devOf } = r;
  const mbF = Array(M).fill(0), mbB = Array(M).fill(0);
  const devF = Array(P).fill(0), devB = Array(P).fill(0);
  const peak = Array(P).fill(0);
  const perTick = {};
  for (const s of steps) {
    (perTick[s.tick] = perTick[s.tick] || new Set());
    if (perTick[s.tick].has(s.d)) return { ok: false, reason: '2/tick' };
    perTick[s.tick].add(s.d);
    if (s.kind === 'F') { if (mbF[s.m] !== s.c) return { ok: false, reason: 'Fdep' }; mbF[s.m]++; devF[s.d]++; }
    else {
      if (mbF[s.m] !== S) return { ok: false, reason: 'Bearly' };
      if (s.c !== S - 1 - mbB[s.m]) return { ok: false, reason: 'Border' };
      mbB[s.m]++; devB[s.d]++;
    }
    peak[s.d] = Math.max(peak[s.d], devF[s.d] - devB[s.d]);
  }
  if (mbF.some(x => x !== S) || mbB.some(x => x !== S)) return { ok: false, reason: 'incomplete' };
  return { ok: true, peak: Math.max(...peak), ticks: Math.max(...steps.map(s => s.tick)) + 1 };
}
// Find minimum deadlock-free K for each (P,V,M), verify it only depends on P,V (not M).
const summary = {};
let allOk = true;
for (const P of [1, 2, 3, 4])
  for (const V of [1, 2, 3])
    for (const M of [1, 2, 3, 4, 8, 16]) {
      let minK = null, info = null;
      for (let K = 1; K <= P * V + 2; K++) {
        const c = check(P, V, M, K);
        if (c.ok) { minK = K; info = c; break; }
      }
      const key = `P${P}V${V}`;
      (summary[key] = summary[key] || {})[`M${M}`] = minK ? `K${minK},pk${info.peak},t${info.ticks}` : 'DEADLOCK';
      if (!minK) allOk = false;
    }
console.log('all configs found a deadlock-free bounded K:', allOk);
for (const k of Object.keys(summary)) console.log(k, JSON.stringify(summary[k]));
