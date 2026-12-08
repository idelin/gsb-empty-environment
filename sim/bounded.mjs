// Bounded-slot interleaved 1F1B.
// Each rank owns a FIXED pool of K activation slots that does NOT depend on M.
// Forward admission is blocked when the pool is full (fCount-bCount == K),
// forcing a backward to free a slot first -> classic bounded 1F1B.
// Policy per rank per tick:
//   if a backward is dependency-ready: do it (frees a slot)   [drain priority]
//   else if pool not full and a forward is ready: admit it
//   else idle (bubble).
// K is chosen from (P,V) only: K = min(P*V, ...) but we will sweep to find
// the minimum deadlock-free K and prove it independent of M.
export function boundedSchedule(P, V, M, K) {
  const S = P * V;
  const devOf = (c) => c % P;
  const mbF = Array(M).fill(0), mbB = Array(M).fill(0);
  const fCount = Array(P).fill(0), bCount = Array(P).fill(0);
  const steps = [];
  const total = S * M;
  let issuedF = 0, issuedB = 0, tick = 0, guard = 0;
  const readyF = (d) => {
    for (let m = 0; m < M; m++) { const c = mbF[m]; if (c < S && devOf(c) === d) return { c, m }; }
    return null;
  };
  const readyB = (d) => {
    for (let m = 0; m < M; m++) if (mbF[m] === S && mbB[m] < S) {
      const c = S - 1 - mbB[m]; if (devOf(c) === d) return { c, m };
    }
    return null;
  };
  while (issuedF < total || issuedB < total) {
    let progressed = false;
    for (let d = 0; d < P; d++) {
      const resident = fCount[d] - bCount[d];
      let op = null;
      const b = readyB(d);
      if (b) op = { ...b, kind: 'B' };
      else if (resident < K) { const f = readyF(d); if (f) op = { ...f, kind: 'F' }; }
      if (!op) continue;
      steps.push({ d, c: op.c, v: Math.floor(op.c / P), m: op.m, kind: op.kind, tick });
      if (op.kind === 'F') { fCount[d]++; mbF[op.m]++; issuedF++; }
      else { bCount[d]++; mbB[op.m]++; issuedB++; }
      progressed = true;
    }
    tick++;
    if (!progressed) return { deadlock: true, steps, P, V, M, S, devOf, fCount, bCount, K };
    if (++guard > total * 8) return { deadlock: true, guard: true, steps, P, V, M, S, devOf, fCount, bCount, K };
  }
  return { deadlock: false, steps, P, V, M, S, devOf, fCount, bCount, K };
}
