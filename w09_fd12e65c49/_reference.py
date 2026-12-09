"""A NumPy implementation of the reference iteration.

This module mirrors the native kernel's update order, epsilon-scaling
stabilisation and dual-potential convention. It is used as a semantic
fallback and as an ``use_native=False`` oracle for differential testing.
"""

from __future__ import annotations

import math


def _masked_logsumexp_rows(x, valid, axis):
    import numpy as np

    reduced_shape = list(x.shape)
    del reduced_shape[axis]
    if not x.size:
        return np.full(reduced_shape, -np.inf, dtype=np.float64)
    with np.errstate(over="ignore", under="ignore", invalid="ignore"):
        m = np.max(np.where(valid, x, -np.inf), axis=axis)
        shifted = np.where(valid, x - np.expand_dims(m, axis), -np.inf)
        s = np.sum(np.exp(shifted), axis=axis)
    with np.errstate(divide="ignore", invalid="ignore"):
        return m + np.log(s)


def _max_change(current, previous, eps, mask):
    import numpy as np

    if not np.any(mask):
        return 0.0
    return float(np.max(np.abs(current[mask] - previous[mask]) / eps))


def solve_single_reference(
    cost,
    a,
    b,
    reg,
    *,
    mode: str = "balanced",
    tau_a: float = math.inf,
    tau_b: float = math.inf,
    max_iter: int = 3000,
    tol: float = 1e-9,
):
    """Return ``(plan, f, g, cost, rowsum, colsum, iterations, error)``."""
    import numpy as np

    c = np.asarray(cost, dtype=np.float64)
    a = np.asarray(a, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    n, m = c.shape
    target_eps = float(reg)
    balanced = mode == "balanced"

    valid = np.isfinite(c)              # +inf entries are disabled edges
    f = np.where(a > 0.0, 0.0, -np.inf)
    g = np.where(b > 0.0, 0.0, -np.inf)

    finite_cost = c[valid]
    cost_range = (
        float(np.max(finite_cost) - np.min(finite_cost))
        if finite_cost.size else 0.0
    )
    anneal = (
        balanced and int(max_iter) >= 500
        and math.isfinite(cost_range) and cost_range > 0.0
        and cost_range / target_eps > 50.0
    )
    eps_cur = max(target_eps, cost_range * 0.5) if anneal else target_eps
    stage_iters = 0
    stage_cap = 250
    stage_tol = 1e-4
    error = math.inf
    converged = False
    iters = 0

    with np.errstate(over="ignore", under="ignore", invalid="ignore",
                     divide="ignore"):
        for it in range(int(max_iter)):
            la = 1.0 if balanced or not math.isfinite(tau_a) \
                else tau_a / (tau_a + eps_cur)
            lb = 1.0 if balanced or not math.isfinite(tau_b) \
                else tau_b / (tau_b + eps_cur)

            x = (g[np.newaxis, :] - c) / eps_cur
            lse = _masked_logsumexp_rows(x, valid, 1)
            if balanced and np.any((a > 0.0) & ~np.isfinite(lse)):
                raise ValueError(
                    "transport problem has no feasible support "
                    "(a positive row has no finite cost edge)"
                )
            loga = np.log(a)
            nf = eps_cur * (loga - lse)
            if not balanced:
                nf = la * nf
            nf = np.where(a > 0.0, nf, -np.inf)
            nf = np.where(np.isfinite(nf) | (nf == -np.inf), nf, 0.0)
            old_f = f
            f = nf

            x = (f[:, np.newaxis] - c) / eps_cur
            lse = _masked_logsumexp_rows(x, valid, 0)
            if balanced and np.any((b > 0.0) & ~np.isfinite(lse)):
                raise ValueError(
                    "transport problem has no feasible support "
                    "(a positive column has no finite cost edge)"
                )
            logb = np.log(b)
            ng = eps_cur * (logb - lse)
            if not balanced:
                ng = lb * ng
            ng = np.where(b > 0.0, ng, -np.inf)
            ng = np.where(np.isfinite(ng) | (ng == -np.inf), ng, 0.0)
            old_g = g
            g = ng

            stage_iters += 1
            if anneal and eps_cur > target_eps:
                fmask = np.isfinite(f) & np.isfinite(old_f)
                gmask = np.isfinite(g) & np.isfinite(old_g)
                fc = _max_change(f, old_f, eps_cur, fmask)
                gc = _max_change(g, old_g, eps_cur, gmask)
                if (fc <= stage_tol and gc <= stage_tol) \
                        or stage_iters >= stage_cap:
                    eps_cur *= 0.5
                    if eps_cur < target_eps * 1.5:
                        eps_cur = target_eps
                    stage_iters = 0
                iters = it + 1
                continue

            if balanced:
                z = (f[:, np.newaxis] + g[np.newaxis, :] - c) / eps_cur
                p = np.where(valid, np.exp(z), 0.0)
                rowsum = np.sum(p, axis=1)
                colsum = np.sum(p, axis=0)
                error = float(max(
                    np.max(np.abs(rowsum - a)),
                    np.max(np.abs(colsum - b)),
                ))
                iters = it + 1
                if error <= tol:
                    converged = True
                    break
            else:
                fmask = np.isfinite(f) & np.isfinite(old_f)
                gmask = np.isfinite(g) & np.isfinite(old_g)
                error = max(
                    _max_change(f, old_f, eps_cur, fmask),
                    _max_change(g, old_g, eps_cur, gmask),
                )
                iters = it + 1
                if error <= tol:
                    converged = True
                    break

        z = (f[:, np.newaxis] + g[np.newaxis, :] - c) / target_eps
        plan = np.where(valid, np.exp(z), 0.0)
        plan = np.where(
            (a[:, np.newaxis] > 0.0) & (b[np.newaxis, :] > 0.0),
            plan,
            0.0,
        )
        rowsum = np.sum(plan, axis=1)
        colsum = np.sum(plan, axis=0)
        marginal_error = float(max(
            np.max(np.abs(rowsum - a)),
            np.max(np.abs(colsum - b)),
        ))
        total = float(np.sum(np.where(valid, plan * c, 0.0)))

    return (
        plan, f, g, total, rowsum, colsum, iters,
        marginal_error, converged,
    )


def solve_batch_reference(
    cost,
    a,
    b,
    reg,
    *,
    mode: str = "balanced",
    tau_a: float = math.inf,
    tau_b: float = math.inf,
    max_iter: int = 3000,
    tol: float = 1e-9,
):
    import numpy as np

    c = np.asarray(cost, dtype=np.float64)
    if c.ndim == 2:
        c = c[np.newaxis, ...]
        single = True
    else:
        single = False
    aa = np.asarray(a, dtype=np.float64)
    bb = np.asarray(b, dtype=np.float64)
    if aa.ndim == 1:
        aa = np.broadcast_to(aa[np.newaxis, :], (c.shape[0], c.shape[1]))
    if bb.ndim == 1:
        bb = np.broadcast_to(bb[np.newaxis, :], (c.shape[0], c.shape[2]))

    B, n, m = c.shape
    plans = np.empty((B, n, m), dtype=np.float64)
    fs = np.empty((B, n), dtype=np.float64)
    gs = np.empty((B, m), dtype=np.float64)
    rows = np.empty((B, n), dtype=np.float64)
    cols = np.empty((B, m), dtype=np.float64)
    costs = np.empty(B, dtype=np.float64)
    iters = np.empty(B, dtype=np.int32)
    errors = np.empty(B, dtype=np.float64)
    converged = np.empty(B, dtype=bool)

    for ib in range(B):
        out = solve_single_reference(
            c[ib], aa[ib], bb[ib], reg,
            mode=mode, tau_a=tau_a, tau_b=tau_b,
            max_iter=max_iter, tol=tol,
        )
        plans[ib], fs[ib], gs[ib], costs[ib], rows[ib], cols[ib], \
            iters[ib], errors[ib], converged[ib] = out

    if single:
        plans, fs, gs = plans[0], fs[0], gs[0]
        rows, cols = rows[0], cols[0]
    return plans, fs, gs, costs, rows, cols, iters, errors, converged

