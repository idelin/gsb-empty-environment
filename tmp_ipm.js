function tridiagSolve(N, diag, off, rhs) {
  const cp = new Float64Array(N), dp = new Float64Array(N);
  cp[0] = off[0] / diag[0];
  dp[0] = rhs[0] / diag[0];
  for (let i = 1; i < N; i++) {
    const denom = diag[i] - off[i - 1] * cp[i - 1];
    if (i < N - 1) cp[i] = off[i] / denom;
    dp[i] = (rhs[i] - off[i - 1] * dp[i - 1]) / denom;
  }
  const x = new Float64Array(N);
  x[N - 1] = dp[N - 1];
  for (let i = N - 2; i >= 0; i--) x[i] = dp[i] - cp[i] * x[i + 1];
  return x;
}

function objective(N, v, v0, invM, tau, Jv) {
  let f = 0;
  for (let i = 0; i < N; i++) f += 0.5 * invM[i] * (v[i] - v0[i]) ** 2;
  for (let c = 0; c < N - 1; c++) {
    if (Jv[c] <= 0) return Infinity;
    f -= tau * Math.log(Jv[c]);
  }
  return f;
}

function run(N, ratio, tau0, maxit, verbose) {
  const invM = new Float64Array(N);
  for (let i = 0; i < N; i++) invM[i] = Math.pow(ratio, i / (N - 1));
  const v0 = new Float64Array(N);
  for (let i = 0; i < N; i++) v0[i] = -1 - 0.5 * Math.sin(i * 0.7);
  let v = new Float64Array(v0);
  for (let i = 0; i < N; i++) v[i] += 2 * i + 1;
  let tau = tau0;
  let it = 0;
  for (let outer = 0; outer < 60; outer++) {
    // Newton at current tau, up to 3 inner iterations
    for (let inner = 0; inner < 5; inner++) {
      const Jv = new Float64Array(N - 1);
      for (let c = 0; c < N - 1; c++) Jv[c] = v[c + 1] - v[c];
      let minS = Infinity;
      for (let c = 0; c < N - 1; c++) minS = Math.min(minS, Jv[c]);
      if (minS <= 0) {
        // restore by moving v toward v0
        for (let i = 0; i < N; i++) v[i] += 0.05;
        inner--;
        if (inner < 0) break;
        continue;
      }
      const diag = new Float64Array(N), off = new Float64Array(N - 1);
      const grad = new Float64Array(N);
      for (let i = 0; i < N; i++) { diag[i] = 1 / invM[i]; grad[i] = (v[i] - v0[i]) / invM[i]; }
      for (let c = 0; c < N - 1; c++) {
        const wt = tau / (Jv[c] * Jv[c]);
        diag[c] += wt; diag[c + 1] += wt; off[c] = -wt;
        const lt = tau / Jv[c];
        grad[c] -= lt; grad[c + 1] += lt;
      }
      const dv = tridiagSolve(N, diag, off, new Float64Array(N).map((_, i) => -grad[i]));
      const merit0 = objective(N, v, v0, invM, tau, Jv);
      let step = 1;
      let accepted = false;
      for (let ls = 0; ls < 30; ls++) {
        const vt = new Float64Array(N);
        for (let i = 0; i < N; i++) vt[i] = v[i] + step * dv[i];
        const jvt = new Float64Array(N - 1);
        let ok = true;
        for (let c = 0; c < N - 1; c++) { jvt[c] = vt[c + 1] - vt[c]; if (jvt[c] <= 0) ok = false; }
        if (ok && objective(N, vt, v0, invM, tau, jvt) <= merit0 + 1e-4 * step * dot(dv, grad)) {
          v = vt; accepted = true; break;
        }
        step *= 0.5;
      }
      if (!accepted) { tau = Math.min(tau * 1.5, tau0); break; }
      it++;
      // check Newton decrement
      if (dot(dv, grad) < 0 && -dot(dv, grad) < 1e-12) break;
    }
    // complementarity residuals
    let maxProd = 0;
    for (let c = 0; c < N - 1; c++) {
      const s = v[c + 1] - v[c];
      const lam = tau / s;
      maxProd = Math.max(maxProd, Math.abs(lam * s));
    }
    if (tau < 1e-13) break;
    tau *= 0.2;
  }
  if (verbose) console.log(`N ${N} ratio ${ratio} tau0 ${tau0} it ${it} tau ${tau} prod ${tau}`);
  return it;
}
function dot(a, b) { let s = 0; for (let i = 0; i < a.length; i++) s += a[i] * b[i]; return s; }

for (const N of [100]) {
  for (const ratio of [1, 1e4]) {
    for (const tau0 of [1, 0.1]) {
      run(N, ratio, tau0, 0, true);
    }
  }
}
