// 1D chain prototype for ADMM iteration counts.
function solveH(N, invM, rho, rhs) {
  const diag = new Float64Array(N), off = new Float64Array(N - 1);
  for (let i = 0; i < N; i++) diag[i] = 1 / invM[i];
  for (let c = 0; c < N - 1; c++) {
    diag[c] += rho;
    diag[c + 1] += rho;
    off[c] = -rho;
  }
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

function run(N, ratio, rho, maxit, verbose) {
  const invM = new Float64Array(N);
  for (let i = 0; i < N; i++) invM[i] = Math.pow(ratio, i / (N - 1));
  const v0 = new Float64Array(N);
  for (let i = 0; i < N; i++) v0[i] = -1 - 0.5 * Math.sin(i * 0.7);
  let z = new Float64Array(N - 1), u = new Float64Array(N - 1);
  const Jv = new Float64Array(N - 1);
  for (let c = 0; c < N - 1; c++) z[c] = Math.max(0, v0[c + 1] - v0[c]);
  let pr = 0, dr = 0;
  let it = maxit;
  for (let k = 0; k < maxit; k++) {
    const rhs = new Float64Array(N);
    for (let i = 0; i < N; i++) rhs[i] = invM[i] * v0[i];
    for (let c = 0; c < N - 1; c++) {
      const t = rho * (z[c] - u[c]);
      rhs[c] -= t;
      rhs[c + 1] += t;
    }
    const v = solveH(N, invM, rho, rhs);
    const zold = z.slice();
    pr = 0; dr = 0;
    for (let c = 0; c < N - 1; c++) {
      Jv[c] = v[c + 1] - v[c];
      const w = Jv[c] + u[c];
      z[c] = Math.max(0, w);
      u[c] += Jv[c] - z[c];
      pr = Math.max(pr, Math.abs(Jv[c] - z[c]));
      dr = Math.max(dr, rho * Math.abs(z[c] - zold[c]));
    }
    if (pr < 1e-13 && dr < 1e-13) { it = k + 1; break; }
  }
  if (verbose) console.log(`N ${N} ratio ${ratio} rho ${rho} it ${it} pr ${pr} dr ${dr}`);
  return it;
}

for (const N of [100, 1000, 5000]) {
  for (const ratio of [1, 1e4]) {
    for (const rho of [0.1, 1, 10, 100]) {
      run(N, ratio, rho, 5000, true);
    }
  }
}
