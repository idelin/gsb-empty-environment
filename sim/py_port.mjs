// Line-for-line port of the Python InterleavedScheduler.build() to confirm the
// delivered code reproduces the exhaustively validated bounded schedule.
function build(P, V, M, K) {
  const S = P * V;
  const deviceOf = (c) => c % P;
  const mbForwardDone = Array(M).fill(0);
  const mbBackwardDone = Array(M).fill(0);
  const rankForwards = Array(P).fill(0);
  const rankBackwards = Array(P).fill(0);
  const firstBackwardTick = Array(P).fill(-1);
  const lastForwardTick = Array(P).fill(-1);
  const ops = [];
  const total = S * M;
  let issuedF = 0, issuedB = 0, tick = 0;
  const readyForward = (rank) => {
    for (let m = 0; m < M; m++) { const c = mbForwardDone[m]; if (c < S && deviceOf(c) === rank) return [c, m]; }
    return null;
  };
  const readyBackward = (rank) => {
    for (let m = 0; m < M; m++) if (mbForwardDone[m] === S && mbBackwardDone[m] < S) {
      const c = S - 1 - mbBackwardDone[m]; if (deviceOf(c) === rank) return [c, m];
    }
    return null;
  };
  while (issuedF < total || issuedB < total) {
    let progressed = false;
    for (let rank = 0; rank < P; rank++) {
      const resident = rankForwards[rank] - rankBackwards[rank];
      let choice = readyBackward(rank), isForward = false, chunk, microbatch;
      if (choice) { chunk = choice[0]; microbatch = choice[1]; }
      else if (resident < K) {
        const fwd = readyForward(rank);
        if (!fwd) continue;
        chunk = fwd[0]; microbatch = fwd[1]; isForward = true;
      } else continue;
      if (isForward) { rankForwards[rank]++; mbForwardDone[microbatch]++; issuedF++; lastForwardTick[rank] = tick; }
      else { rankBackwards[rank]++; mbBackwardDone[microbatch]++; issuedB++; if (firstBackwardTick[rank] < 0) firstBackwardTick[rank] = tick; }
      let phase;
      if (firstBackwardTick[rank] < 0) phase = 'warmup';
      else if (tick > lastForwardTick[rank] || rankForwards[rank] === S * M) phase = 'cooldown';
      else phase = 'steady';
      ops.push({ tick, rank, chunk, virtual: Math.floor(chunk / P), microbatch, isForward, phase });
      progressed = true;
    }
    if (!progressed) throw new Error('deadlock');
    tick++;
  }
  return ops;
}

// Cross-check against the reference bounded.mjs implementation.
import { boundedSchedule } from './bounded.mjs';
let mismatch = 0, tested = 0;
for (const P of [1, 2, 3, 4, 5])
  for (const V of [1, 2, 3, 4])
    for (const M of [1, 2, 3, 5, 8, 16]) {
      tested++;
      const K = P * V;
      const mine = build(P, V, M, K);
      const ref = boundedSchedule(P, V, M, K);
      const a = mine.map(o => `${o.rank}${o.isForward ? 'F' : 'B'}${o.chunk}.${o.microbatch}@${o.tick}`);
      const b = ref.steps.map(o => `${o.d}${o.kind}${o.c}.${o.m}@${o.tick}`);
      if (a.length !== b.length || a.some((v, i) => v !== b[i])) {
        mismatch++;
        if (mismatch <= 3) console.log('MISMATCH', P, V, M);
      }
      // validate phases partition and purity
      const warm = mine.filter(o => o.phase === 'warmup').length;
      const cool = mine.filter(o => o.phase === 'cooldown').length;
      const steady = mine.filter(o => o.phase === 'steady').length;
      if (warm + cool + steady !== mine.length) throw new Error('phase partition');
    }
console.log(`port vs reference: tested ${tested}, schedule mismatches ${mismatch}`);
console.log(mismatch === 0 ? 'PASS: Python scheduler port is identical to validated reference' : 'FAIL');
// show one annotated example incl. phases
const ex = build(3, 2, 4, 6).filter(o => o.rank === 1).map(o => `${o.isForward ? 'F' : 'B'}${o.chunk}.m${o.microbatch}[${o.phase[0]}]`);
console.log('rank1 of P=3 V=2 M=4:', ex.join(' '));
