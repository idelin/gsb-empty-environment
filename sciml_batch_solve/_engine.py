"""批量线性求解引擎（NumPy/SciPy 核心）。

设计要点（针对"同批病态样本污染正常样本"问题）：

1. 每个样本的数值路径完全独立，与批内其他样本的条件数、秩、规模无关。
   - 适定方阵走批量 LU 快速路径（``numpy.linalg.solve`` 的 gufunc 循环，
     对每个矩阵调用同一 LAPACK ``dgesv``，结果与逐个求解逐位一致）；
   - 每个样本单独做残差校验，未通过者改走 SVD 路径；
   - SVD 截断阈值按该样本自身的奇异值谱自适应
     （``eps * max(m, n) * sigma_max``），绝不使用批统一截断阈值。
2. 因此同一样本在单独运行、乱序拼批、与高条件数/秩亏样本混批时，
   前向解与反传梯度保持一致（误差远在 1e-6 以内）。
3. 反向传播采用隐式微分（ImplicitDiff）的解析伴随公式：
   - 非奇异方阵：``grad_A = -lambda x^T``，``lambda`` 满足 ``A^T lambda = g``；
   - 秩亏最小范数最小二乘（damping=0）：Golub-Pereyra 伪逆微分公式；
   - Tikhonov 阻尼（damping>0）：对 ``H = A^T A + damping * I`` 的解析伴随。
"""

from __future__ import annotations

import numpy as np

_EPS = np.finfo(np.float64).eps

_LU = 0
_SVD = 1

__all__ = ["solve_batch", "solve_batch_vjp", "BatchSolveCache"]


class BatchSolveCache:
    """前向求解的每样本分解缓存，供反向 VJP 复用（避免重复分解）。"""

    __slots__ = (
        "batch_shape",
        "m",
        "n",
        "methods",
        "svd_idx",
        "svd_U",
        "svd_s",
        "svd_Vt",
        "svd_keep",
        "damping",
    )

    def __init__(self, batch_shape, m, n, methods, svd_idx, svd, damping):
        self.batch_shape = batch_shape
        self.m = m
        self.n = n
        self.methods = methods
        self.svd_idx = svd_idx
        if svd is None:
            self.svd_U = self.svd_s = self.svd_Vt = self.svd_keep = None
        else:
            self.svd_U, self.svd_s, self.svd_Vt, self.svd_keep = svd
        self.damping = float(damping)


def _batched_lu_solve(A_flat, b_flat, workers):
    """批量 LU 求解；每个矩阵由同一 LAPACK dgesv 独立处理。

    多线程分片只是改变样本的分组与执行顺序，每个样本仍由相同的
    LAPACK 调用处理相同的数据，因此结果与单线程逐位一致。
    """
    B = A_flat.shape[0]
    if workers and workers > 1 and B >= 2 * workers:
        from concurrent.futures import ThreadPoolExecutor

        splits = [s for s in np.array_split(np.arange(B), workers) if s.size]
        with ThreadPoolExecutor(max_workers=len(splits)) as pool:
            parts = list(
                pool.map(lambda s: np.linalg.solve(A_flat[s], b_flat[s]), splits)
            )
        return np.concatenate(parts, axis=0)
    return np.linalg.solve(A_flat, b_flat)


def _gesv_single(a, b):
    """SciPy LAPACK dgesv 的逐样本安全封装（不抛异常，返回状态）。"""
    from scipy.linalg import get_lapack_funcs

    try:
        (gesv,) = get_lapack_funcs(("gesv",), (a, b))
        _, _, x, info = gesv(a.copy(), b.copy())
        if info == 0 and np.isfinite(x).all():
            return x, True
    except Exception:
        pass
    return None, False


def _residual_ok(A_flat, b_flat, x_flat, tol):
    """逐样本相对残差（后向误差）校验，尺度感知且与批组成无关。"""
    r = np.matmul(A_flat, x_flat[..., None])[..., 0] - b_flat
    nrm_r = np.linalg.norm(r, axis=1)
    nrm_A = np.linalg.norm(A_flat, axis=(1, 2))
    nrm_x = np.linalg.norm(x_flat, axis=1)
    nrm_b = np.linalg.norm(b_flat, axis=1)
    denom = nrm_A * nrm_x + nrm_b
    rel = np.zeros_like(nrm_r)
    np.divide(nrm_r, denom, out=rel, where=denom > 0)
    finite = np.isfinite(x_flat).all(axis=1) & np.isfinite(rel)
    return finite & (rel <= tol)


def _svd_solve(A_sub, b_sub, damping):
    """SVD 路径：逐样本自适应截断（damping=0）或 Tikhonov 滤波（damping>0）。

    截断阈值只依赖该样本自身的 sigma_max，与批内其他样本无关。
    """
    m, n = A_sub.shape[-2], A_sub.shape[-1]
    U, s, Vt = np.linalg.svd(A_sub, full_matrices=False)
    if damping > 0.0:
        filt = s / (s * s + damping)
        keep = None
    else:
        tol = _EPS * max(m, n) * s[..., :1]
        keep = s > tol
        s_safe = np.where(keep, s, 1.0)
        filt = np.where(keep, 1.0 / s_safe, 0.0)
    Utb = np.einsum("bmk,bm->bk", U, b_sub)
    x = np.einsum("bkn,bk->bn", Vt, filt * Utb)
    return x, (U, s, Vt, keep)


def solve_batch(A, b, damping=0.0, residual_tol=1e-8, workers=1, return_cache=False):
    """批量求解线性系统。

    参数
    ----
    A : (..., m, n) array_like
        系数矩阵（可带任意批维；单个样本直接传 (m, n)）。
    b : (..., m) array_like
        右端项。
    damping : float
        Tikhonov 阻尼 delta >= 0。delta = 0 时为（截断）伪逆最小范数解；
        delta > 0 时求解 min ||Ax - b||^2 + delta ||x||^2。
    residual_tol : float
        LU 快速路径的逐样本相对残差阈值，超过即改走 SVD 路径。
    workers : int
        LU 快速路径的线程分片数（不改变任何数值结果）。
    return_cache : bool
        为 True 时同时返回 BatchSolveCache 供 solve_batch_vjp 使用。

    返回
    ----
    x : (..., n) ndarray（float64）
    cache : BatchSolveCache（仅 return_cache=True）
    """
    A = np.asarray(A, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    if A.ndim < 2:
        raise ValueError("A 至少需要 2 维 (m, n)")
    m, n = A.shape[-2], A.shape[-1]
    if b.ndim != A.ndim - 1 or b.shape[-1] != m:
        raise ValueError("b 的形状必须为 A.shape[:-2] + (m,)")
    damping = float(damping)
    if damping < 0.0:
        raise ValueError("damping 必须 >= 0（零阻尼边界请显式传 0.0）")
    if not (np.isfinite(A).all() and np.isfinite(b).all()):
        raise FloatingPointError("A 或 b 含有 NaN/Inf，无法可靠求解")

    batch_shape = A.shape[:-2]
    B = int(np.prod(batch_shape)) if batch_shape else 1
    A_flat = A.reshape(B, m, n)
    b_flat = b.reshape(B, m)
    x_flat = np.zeros((B, n), dtype=np.float64)
    methods = np.full(B, _SVD, dtype=np.int8)

    lu_ok = np.zeros(B, dtype=bool)
    if damping == 0.0 and m == n and B > 0:
        x_lu = np.zeros((B, n), dtype=np.float64)
        try:
            x_lu = _batched_lu_solve(A_flat, b_flat, workers)
            lu_ok = _residual_ok(A_flat, b_flat, x_lu, residual_tol)
        except np.linalg.LinAlgError:
            # 批内存在精确奇异矩阵：逐样本用 SciPy dgesv 安全求解，
            # 奇异样本留给 SVD 路径，正常样本结果不受影响。
            computed = np.zeros(B, dtype=bool)
            for i in range(B):
                xi, oki = _gesv_single(A_flat[i], b_flat[i])
                if oki:
                    x_lu[i] = xi
                    computed[i] = True
            lu_ok = computed & _residual_ok(A_flat, b_flat, x_lu, residual_tol)
        x_flat[lu_ok] = x_lu[lu_ok]
        methods[lu_ok] = _LU

    svd_idx = np.nonzero(~lu_ok)[0]
    svd = None
    if svd_idx.size:
        x_svd, svd = _svd_solve(A_flat[svd_idx], b_flat[svd_idx], damping)
        x_flat[svd_idx] = x_svd

    x = x_flat.reshape(batch_shape + (n,))
    if not return_cache:
        return x
    cache = BatchSolveCache(batch_shape, m, n, methods, svd_idx, svd, damping)
    return x, cache


def solve_batch_vjp(A, b, x, g, cache):
    """隐式微分的向量-雅可比积（反向传播）。

    给定前向解 x、solve_batch 返回的 cache 以及上游梯度 g = dL/dx，
    返回 (grad_A, grad_b)。所有公式均为解析伴随，逐样本独立计算。

    - LU 样本（非奇异方阵）：lambda = A^{-T} g，grad_A = -lambda x^T。
    - SVD 样本、damping > 0（Tikhonov）：
        mu = H^{-1} g, lambda = A mu, w = b - A x
        grad_A = w mu^T - lambda x^T,  grad_b = lambda
        其中 H = A^T A + delta I，H^{-1} 用经济型 SVD 精确构造
        （含零空间方向上的 1/delta 项）。
    - SVD 样本、damping = 0（秩亏最小范数最小二乘，Golub-Pereyra）：
        lambda = A^{+T} g, w = b - A x
        grad_A = -lambda x^T + w (A^+ lambda)^T
                 + (A^{+T} x) ((I - A^+ A) g)^T
        grad_b = lambda
    """
    A = np.asarray(A, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    x = np.asarray(x, dtype=np.float64)
    g = np.asarray(g, dtype=np.float64)
    m, n = cache.m, cache.n
    batch_shape = cache.batch_shape
    B = int(np.prod(batch_shape)) if batch_shape else 1

    A_flat = A.reshape(B, m, n)
    b_flat = b.reshape(B, m)
    x_flat = x.reshape(B, n)
    g_flat = g.reshape(B, n)

    grad_A = np.zeros((B, m, n), dtype=np.float64)
    grad_b = np.zeros((B, m), dtype=np.float64)

    lu_idx = np.nonzero(cache.methods == _LU)[0]
    if lu_idx.size:
        lam = np.linalg.solve(A_flat[lu_idx].transpose(0, 2, 1), g_flat[lu_idx])
        grad_A[lu_idx] = -np.einsum("bi,bj->bij", lam, x_flat[lu_idx])
        grad_b[lu_idx] = lam

    idx = cache.svd_idx
    if idx is not None and idx.size:
        U, s, Vt, keep = cache.svd_U, cache.svd_s, cache.svd_Vt, cache.svd_keep
        A_sub = A_flat[idx]
        b_sub = b_flat[idx]
        x_sub = x_flat[idx]
        g_sub = g_flat[idx]
        V = Vt.transpose(0, 2, 1)  # (S, n, k)
        Vt_g = np.einsum("bkn,bn->bk", Vt, g_sub)
        w = b_sub - np.einsum("bij,bj->bi", A_sub, x_sub)

        if cache.damping > 0.0:
            inv = 1.0 / (s * s + cache.damping)
            mu = np.einsum("bnk,bk->bn", V, inv * Vt_g)
            mu = mu + (g_sub - np.einsum("bnk,bk->bn", V, Vt_g)) / cache.damping
            Vt_mu = np.einsum("bkn,bn->bk", Vt, mu)
            lam = np.einsum("bmk,bk->bm", U, s * Vt_mu)
            gA = np.einsum("bi,bj->bij", w, mu) - np.einsum(
                "bi,bj->bij", lam, x_sub
            )
            gb = lam
        else:
            s_safe = np.where(keep, s, 1.0)
            sinv = np.where(keep, 1.0 / s_safe, 0.0)
            lam = np.einsum("bmk,bk->bm", U, sinv * Vt_g)  # A^{+T} g
            Ut_lam = np.einsum("bmk,bm->bk", U, lam)
            Ap_lam = np.einsum("bnk,bk->bn", V, sinv * Ut_lam)  # A^+ lambda
            null_g = g_sub - np.einsum(
                "bnk,bk->bn", V, keep.astype(np.float64) * Vt_g
            )  # (I - A^+ A) g
            Vt_x = np.einsum("bkn,bn->bk", Vt, x_sub)
            Apt_x = np.einsum("bmk,bk->bm", U, sinv * Vt_x)  # A^{+T} x
            gA = (
                -np.einsum("bi,bj->bij", lam, x_sub)
                + np.einsum("bi,bj->bij", w, Ap_lam)
                + np.einsum("bi,bj->bij", Apt_x, null_g)
            )
            gb = lam

        grad_A[idx] = gA
        grad_b[idx] = gb

    return grad_A.reshape(batch_shape + (m, n)), grad_b.reshape(batch_shape + (m,))
