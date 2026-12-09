"""Small pure-Python fallback used when NumPy is unavailable."""

from __future__ import annotations

import math

from ._types import DualPotential, EntropyOTResult


def _is_seq(value):
    return isinstance(value, (list, tuple))


def _depth(value, level=0):
    if not _is_seq(value):
        return level
    if len(value) == 0:
        return level + 1
    return _depth(value[0], level + 1)


def _to_floats(value, what, depth=0, expected=None):
    if depth == 0:
        try:
            return float(value)
        except Exception as exc:
            raise ValueError(f"{what} must be numeric") from exc
    if not _is_seq(value):
        raise ValueError(f"{what} must be a nested numeric sequence")
    if expected is not None and len(value) != expected:
        raise ValueError(
            f"{what} has length {len(value)}, expected {expected}"
        )
    return [
        _to_floats(item, what, depth - 1,
                   None if expected is None else None)
        for item in value
    ]


def _convert(value, what):
    if not _is_seq(value) or _depth(value) < 1:
        raise ValueError(f"{what} must be an array-like sequence")
    return _to_floats(value, what, _depth(value))


def _lse(values, eps):
    mx = -math.inf
    for value in values:
        if math.isfinite(value) and value > mx:
            mx = value
    if mx == -math.inf:
        return -math.inf
    total = 0.0
    for value in values:
        if math.isfinite(value):
            total += math.exp(value - mx)
    return mx + math.log(total)


def _solve_one(cost, a, b, reg, kind, tau_a, tau_b, max_iter, tol):
    n = len(cost)
    m = len(cost[0]) if n else 0
    if n == 0 or m == 0:
        raise ValueError(f"invalid CostMatrix dimensions {(n, m)}")
    for row in cost:
        if len(row) != m:
            raise ValueError("CostMatrix rows must have equal length")
        for value in row:
            if math.isnan(value) or value == -math.inf:
                raise ValueError("CostMatrix contains NaN or -inf")
    if len(a) != n:
        raise ValueError(f"left marginal has length {len(a)}, expected {n}")
    if len(b) != m:
        raise ValueError(f"right marginal has length {len(b)}, expected {m}")
    for value in a:
        if not math.isfinite(value) or value < 0.0:
            raise ValueError("left marginal weights must be finite and non-negative")
    for value in b:
        if not math.isfinite(value) or value < 0.0:
            raise ValueError("right marginal weights must be finite and non-negative")

    balanced = kind == "balanced"
    if balanced:
        sa = sum(a)
        sb = sum(b)
        scale = max(1.0, abs(sa), abs(sb))
        if abs(sa - sb) > 1e-6 * scale:
            raise ValueError(
                "balanced transport requires equal total mass on both sides"
            )

    la = 1.0 if balanced or not math.isfinite(tau_a) else tau_a / (tau_a + reg)
    lb = 1.0 if balanced or not math.isfinite(tau_b) else tau_b / (tau_b + reg)
    f = [0.0 if value > 0.0 else -math.inf for value in a]
    g = [0.0 if value > 0.0 else -math.inf for value in b]
    f = list(f)
    g = list(g)
    error = math.inf
    converged = False
    it = -1

    for it in range(int(max_iter)):
        old_f = list(f)
        for i in range(n):
            if a[i] <= 0.0:
                f[i] = -math.inf
                continue
            vals = []
            for j in range(m):
                c = cost[i][j]
                if math.isinf(c) or g[j] == -math.inf:
                    vals.append(-math.inf)
                else:
                    vals.append((g[j] - c) / reg)
            lse = _lse(vals, reg)
            if lse == -math.inf:
                if balanced:
                    raise ValueError(
                        "transport problem has no feasible support "
                        "(a positive row has no finite cost edge)"
                    )
                f[i] = 0.0
            else:
                nf = reg * (math.log(a[i]) - lse)
                if not balanced:
                    nf *= la
                f[i] = nf if math.isfinite(nf) else 0.0

        old_g = list(g)
        for j in range(m):
            if b[j] <= 0.0:
                g[j] = -math.inf
                continue
            vals = []
            for i in range(n):
                c = cost[i][j]
                if math.isinf(c) or f[i] == -math.inf:
                    vals.append(-math.inf)
                else:
                    vals.append((f[i] - c) / reg)
            lse = _lse(vals, reg)
            if lse == -math.inf:
                if balanced:
                    raise ValueError(
                        "transport problem has no feasible support "
                        "(a positive column has no finite cost edge)"
                    )
                g[j] = 0.0
            else:
                ng = reg * (math.log(b[j]) - lse)
                if not balanced:
                    ng *= lb
                g[j] = ng if math.isfinite(ng) else 0.0

        if balanced:
            rsum = [0.0] * n
            csum = [0.0] * m
            for i in range(n):
                if f[i] == -math.inf:
                    continue
                for j in range(m):
                    c = cost[i][j]
                    if math.isinf(c) or g[j] == -math.inf:
                        continue
                    try:
                        p = math.exp((f[i] + g[j] - c) / reg)
                    except OverflowError:
                        p = math.inf
                    rsum[i] += p
                    csum[j] += p
            error = max(
                max((abs(rsum[i] - a[i]) for i in range(n)), default=0.0),
                max((abs(csum[j] - b[j]) for j in range(m)), default=0.0),
            )
            if error <= tol:
                converged = True
                break
        else:
            fc = max(
                (
                    abs(f[i] - old_f[i]) / reg
                    for i in range(n)
                    if f[i] != -math.inf and old_f[i] != -math.inf
                ),
                default=0.0,
            )
            gc = max(
                (
                    abs(g[j] - old_g[j]) / reg
                    for j in range(m)
                    if g[j] != -math.inf and old_g[j] != -math.inf
                ),
                default=0.0,
            )
            error = max(fc, gc)
            if error <= tol:
                converged = True
                break

    plan = [[0.0] * m for _ in range(n)]
    rsum = [0.0] * n
    csum = [0.0] * m
    total = 0.0
    for i in range(n):
        for j in range(m):
            c = cost[i][j]
            p = 0.0
            if a[i] > 0.0 and b[j] > 0.0 and not math.isinf(c) \
                    and f[i] != -math.inf and g[j] != -math.inf:
                try:
                    p = math.exp((f[i] + g[j] - c) / reg)
                except OverflowError:
                    p = math.inf
            plan[i][j] = p
            rsum[i] += p
            csum[j] += p
            if p > 0.0 and math.isfinite(c):
                total += p * c
    marginal = max(
        max((abs(rsum[i] - a[i]) for i in range(n)), default=0.0),
        max((abs(csum[j] - b[j]) for j in range(m)), default=0.0),
    )
    iters = it + 1
    return plan, f, g, total, rsum, csum, iters, marginal, converged


def solve_pure(cost, a, b, reg, kind, tau_a, tau_b, max_iter, tol):
    c = _convert(cost, "CostMatrix")
    depth = _depth(c)
    if depth == 2:
        single = True
        c3 = [c]
    elif depth == 3:
        single = False
        c3 = c
    else:
        raise ValueError(
            "CostMatrix must have shape (n, m) or (batch, n, m)"
        )
    B = len(c3)
    n = len(c3[0]) if B else 0
    m = len(c3[0][0]) if n else 0
    if B < 1 or n < 1 or m < 1:
        raise ValueError(f"invalid CostMatrix dimensions {(B, n, m)}")
    for inst in c3:
        if len(inst) != n:
            raise ValueError("CostMatrix batches must have a consistent n")
        for row in inst:
            if len(row) != m:
                raise ValueError("CostMatrix rows must have equal length")

    aa = _convert(a, "left marginal")
    bb = _convert(b, "right marginal")
    if _depth(aa) == 1:
        aa = [aa for _ in range(B)]
    if _depth(bb) == 1:
        bb = [bb for _ in range(B)]
    if len(aa) == 1 and B > 1:
        aa = aa * B
    if len(bb) == 1 and B > 1:
        bb = bb * B
    if len(aa) != B or len(bb) != B:
        raise ValueError("marginal batch size does not match CostMatrix")

    plans = []
    fs = []
    gs = []
    rows = []
    cols = []
    costs = []
    iters = []
    errors = []
    conv = []
    for ib in range(B):
        out = _solve_one(
            c3[ib], aa[ib], bb[ib], reg, kind, tau_a, tau_b,
            max_iter, tol,
        )
        plans.append(out[0])
        fs.append(out[1])
        gs.append(out[2])
        costs.append(out[3])
        rows.append(out[4])
        cols.append(out[5])
        iters.append(out[6])
        errors.append(out[7])
        conv.append(out[8])

    if single:
        plan, f, g, rows, cols = plans[0], fs[0], gs[0], rows[0], cols[0]
        cost_out = costs[0]
        iter_out = iters[0]
        err_out = errors[0]
        conv_out = conv[0]
    else:
        plan, f, g = plans, fs, gs
        cost_out = costs
        iter_out = max(iters, default=0)
        err_out = max(errors, default=0.0)
        conv_out = all(conv)

    dual = DualPotential(
        f, g, reg, batched=not single, mode=kind,
        tau_a=None if kind == "balanced" else tau_a,
        tau_b=None if kind == "balanced" else tau_b,
    )
    result = EntropyOTResult(
        plan, dual, cost_out,
        marginal_error=err_out,
        row_marginals=rows,
        col_marginals=cols,
        iterations=iter_out,
        converged=conv_out,
        batched=not single,
        mode=kind,
        cost_matrix=c3[0] if single else c3,
    )
    result.iteration_counts = iters
    result.marginal_errors = errors
    result.converged_each = conv
    return result

