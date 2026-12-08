"""线性系统灵敏度校验工具。

提供两类校验：

1. ``sensitivity_report``：前向可靠性诊断——逐样本相对残差、数值秩、
   条件数估计以及由条件数放大的前向误差界。
2. ``taylor_check``：反传梯度（隐式微分）校验——沿随机方向 (dA, db)
   做 Taylor 测试，验证
   ``g . (x(A+eps*dA, b+eps*db) - x) = eps * (grad_A.dA + grad_b.db) + O(eps^2)``，
   即剩余量随 eps 二阶收敛。

   两类样本会被自动识别并排除在剩余量统计之外：
   - 秩亏样本（damping=0 且数值秩亏损）：伪逆映射在秩变化处不光滑；
   - 扰动超出线性区域的样本（``cond * eps * 相对扰动 > lin_tol``）：
     此时 Taylor 一阶展开本身不再适用，属于校验前提不满足而非梯度错误。
"""

from __future__ import annotations

import numpy as np

from ._engine import _EPS, solve_batch, solve_batch_vjp

__all__ = ["sensitivity_report", "taylor_check"]


def _flatten(A, b):
    A = np.asarray(A, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    m, n = A.shape[-2], A.shape[-1]
    batch_shape = A.shape[:-2]
    B = int(np.prod(batch_shape)) if batch_shape else 1
    return A.reshape(B, m, n), b.reshape(B, m), batch_shape, m, n, B


def _svd_spectrum(A_flat, m, n):
    s = np.linalg.svd(A_flat, compute_uv=False)
    smax = s[:, 0]
    tol = _EPS * max(m, n) * smax
    rank = (s > tol[:, None]).sum(axis=1)
    above = np.where(s > tol[:, None], s, np.inf)
    smin = above.min(axis=1)
    with np.errstate(divide="ignore", invalid="ignore"):
        cond = np.where(np.isfinite(smin) & (smin > 0), smax / smin, np.inf)
    return smax, smin, rank, cond


def sensitivity_report(A, b, x=None, damping=0.0):
    """逐样本灵敏度诊断报告（所有数组形状均为 A 的批维形状）。"""
    A_flat, b_flat, batch_shape, m, n, B = _flatten(A, b)
    if x is None:
        x = solve_batch(A, b, damping=damping)
    x_flat = np.asarray(x, dtype=np.float64).reshape(B, n)

    r = np.matmul(A_flat, x_flat[..., None])[..., 0] - b_flat
    nrm_r = np.linalg.norm(r, axis=1)
    denom = (
        np.linalg.norm(A_flat, axis=(1, 2)) * np.linalg.norm(x_flat, axis=1)
        + np.linalg.norm(b_flat, axis=1)
    )
    rel_resid = np.zeros(B)
    np.divide(nrm_r, denom, out=rel_resid, where=denom > 0)

    smax, smin, rank, cond = _svd_spectrum(A_flat, m, n)
    fwd_bound = cond * rel_resid

    out = {
        "rel_residual": rel_resid,
        "sigma_max": smax,
        "sigma_min": np.where(np.isfinite(smin), smin, 0.0),
        "rank": rank,
        "full_rank": rank == min(m, n),
        "cond": cond,
        "forward_error_bound": fwd_bound,
    }
    return {k: v.reshape(batch_shape) for k, v in out.items()}


def taylor_check(A, b, damping=0.0, epsilons=(1e-3, 1e-5, 1e-7), seed=0,
                 lin_tol=1e-2):
    """隐式微分梯度的 Taylor 校验。

    返回 dict：键为 eps，值为包含以下字段的 dict：
    - ``max_remainder`` / ``mean_remainder``：被纳入统计的样本上
      二阶剩余量的最大/均值（应随 eps 二阶下降）；
    - ``n_checked``：纳入统计的样本数；
    - ``n_excluded``：被排除的样本总数（秩亏 + 超出线性区域）；
    - ``n_excluded_rank_deficient``：其中因秩亏被排除的样本数。
    """
    A_flat, b_flat, batch_shape, m, n, B = _flatten(A, b)
    x0, cache = solve_batch(A_flat, b_flat, damping=damping, return_cache=True)

    _, _, rank, cond = _svd_spectrum(A_flat, m, n)
    rank_deficient = (rank < min(m, n)) if damping == 0.0 else np.zeros(B, bool)

    rng = np.random.default_rng(seed)
    dA = rng.standard_normal((B, m, n))
    db = rng.standard_normal((B, m))
    gvec = rng.standard_normal((B, n))
    dA /= np.linalg.norm(dA, axis=(1, 2), keepdims=True)
    db /= np.linalg.norm(db, axis=1, keepdims=True)
    gvec /= np.linalg.norm(gvec, axis=1, keepdims=True)

    gA, gb = solve_batch_vjp(A_flat, b_flat, x0, gvec, cache)
    directional = np.einsum("bij,bij->b", gA, dA) + np.einsum("bi,bi->b", gb, db)

    nrm_A = np.linalg.norm(A_flat, axis=(1, 2))
    nrm_b = np.linalg.norm(b_flat, axis=1)
    rel_pert = np.zeros(B)
    np.divide(1.0, nrm_A, out=rel_pert, where=nrm_A > 0)
    tmp = np.zeros(B)
    np.divide(1.0, nrm_b, out=tmp, where=nrm_b > 0)
    rel_pert = rel_pert + tmp
    with np.errstate(over="ignore", invalid="ignore"):
        change_per_eps = cond * rel_pert
    change_per_eps = np.where(np.isfinite(change_per_eps), change_per_eps, np.inf)

    results = {}
    for eps in epsilons:
        included = (~rank_deficient) & (change_per_eps * eps <= lin_tol)
        x_eps = solve_batch(A_flat + eps * dA, b_flat + eps * db, damping=damping)
        actual = np.einsum("bi,bi->b", gvec, x_eps - x0)
        remainder = np.abs(actual - eps * directional)
        rem = remainder[included]
        results[eps] = {
            "max_remainder": float(rem.max()) if rem.size else 0.0,
            "mean_remainder": float(rem.mean()) if rem.size else 0.0,
            "n_checked": int(included.sum()),
            "n_excluded": int((~included).sum()),
            "n_excluded_rank_deficient": int(rank_deficient.sum()),
        }
    return results
