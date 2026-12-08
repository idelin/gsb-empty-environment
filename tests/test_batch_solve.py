"""批量线性求解与微分对齐组件的测试套件。

运行：pytest tests/ -q
"""

import numpy as np
import pytest

from sciml_batch_solve import (
    solve_batch,
    solve_batch_vjp,
    sensitivity_report,
    taylor_check,
)

TOL = 1e-6


def _rel_err(a, b):
    a = np.asarray(a, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    denom = np.maximum(np.abs(b), 1e-30)
    return np.max(np.abs(a - b) / denom)


def make_mixed_systems(seed=0, n=8):
    """构造混合难度样本：适定/病态/秩亏/奇异/极端尺度。"""
    rng = np.random.default_rng(seed)
    As, bs, tags = [], [], []

    def add(A, b, tag):
        As.append(np.asarray(A, dtype=np.float64))
        bs.append(np.asarray(b, dtype=np.float64))
        tags.append(tag)

    for kappa in (1e1, 1e4, 1e8, 1e12):
        U, _ = np.linalg.qr(rng.standard_normal((n, n)))
        V, _ = np.linalg.qr(rng.standard_normal((n, n)))
        s = np.logspace(0, -np.log10(kappa), n)
        A = U @ np.diag(s) @ V.T
        add(A, rng.standard_normal(n), f"cond={kappa:.0e}")

    r = n - 2  # 秩亏：rank r < n
    A = rng.standard_normal((n, r)) @ rng.standard_normal((r, n))
    add(A, rng.standard_normal(n), "rank-deficient")

    add(np.zeros((n, n)), rng.standard_normal(n), "singular-zero")
    add(np.zeros((n, n)), np.zeros(n), "zero-system")

    d1 = np.logspace(-8, 8, n)
    d2 = np.logspace(8, -8, n)
    M = rng.standard_normal((n, n)) + n * np.eye(n)
    add(np.diag(d1) @ M @ np.diag(d2), rng.standard_normal(n) * 1e4, "extreme-scale")

    return np.stack(As), np.stack(bs), tags


def test_forward_consistency_solo_batch_shuffled():
    A, b, tags = make_mixed_systems()
    x_batch = solve_batch(A, b)
    rng = np.random.default_rng(1)
    perm = rng.permutation(len(A))
    x_shuf = solve_batch(A[perm], b[perm])
    x_shuf_unperm = np.empty_like(x_shuf)
    x_shuf_unperm[perm] = x_shuf
    for i in range(len(A)):
        x_solo = solve_batch(A[i], b[i])
        assert _rel_err(x_batch[i], x_solo) < TOL, f"solo vs batch: {tags[i]}"
        assert _rel_err(x_shuf_unperm[i], x_solo) < TOL, f"shuffled: {tags[i]}"


def test_forward_consistency_with_workers():
    A, b, tags = make_mixed_systems()
    x1 = solve_batch(A, b, workers=1)
    x4 = solve_batch(A, b, workers=4)
    for i in range(len(A)):
        assert _rel_err(x4[i], x1[i]) < TOL, tags[i]


def test_gradient_consistency_solo_batch_shuffled():
    A, b, tags = make_mixed_systems()
    rng = np.random.default_rng(2)
    g = rng.standard_normal(A.shape[0] * A.shape[2]).reshape(A.shape[0], A.shape[2])
    x, cache = solve_batch(A, b, return_cache=True)
    gA, gb = solve_batch_vjp(A, b, x, g, cache)
    perm = rng.permutation(len(A))
    x_p, cache_p = solve_batch(A[perm], b[perm], return_cache=True)
    gA_p, gb_p = solve_batch_vjp(A[perm], b[perm], x_p, g[perm], cache_p)
    for i in range(len(A)):
        x_s, cache_s = solve_batch(A[i], b[i], return_cache=True)
        gA_s, gb_s = solve_batch_vjp(A[i], b[i], x_s, g[i], cache_s)
        j = int(np.nonzero(perm == i)[0][0])
        assert _rel_err(gA[i], gA_s) < TOL, f"grad_A solo: {tags[i]}"
        assert _rel_err(gb[i], gb_s) < TOL, f"grad_b solo: {tags[i]}"
        assert _rel_err(gA_p[j], gA_s) < TOL, f"grad_A shuffled: {tags[i]}"
        assert _rel_err(gb_p[j], gb_s) < TOL, f"grad_b shuffled: {tags[i]}"


def test_sensitivity_report():
    A, b, tags = make_mixed_systems()
    rep = sensitivity_report(A, b)
    well = np.array(
        [t.startswith("cond=1e+01") or t.startswith("cond=1e+04") for t in tags]
    )
    assert np.all(rep["rel_residual"][well] < 1e-10)
    assert np.all(rep["full_rank"][well])
    assert not rep["full_rank"][tags.index("rank-deficient")]
    assert not rep["full_rank"][tags.index("singular-zero")]


def _well_conditioned_batch(seed=10, n=6, kappas=(1e1, 3e1)):
    rng = np.random.default_rng(seed)
    As = []
    for kappa in kappas:
        U, _ = np.linalg.qr(rng.standard_normal((n, n)))
        V, _ = np.linalg.qr(rng.standard_normal((n, n)))
        s = np.logspace(0, -np.log10(kappa), n)
        As.append(U @ np.diag(s) @ V.T)
    return np.stack(As), rng.standard_normal((len(kappas), n))


def test_taylor_check_well_conditioned():
    A, b = _well_conditioned_batch()
    out = taylor_check(A, b, epsilons=(1e-6, 1e-7, 1e-8))
    for eps, res in out.items():
        assert res["n_excluded"] == 0, f"eps={eps}: 样本被意外排除"
        assert res["max_remainder"] < TOL, f"eps={eps}: 梯度 Taylor 校验失败"
    # 二阶收敛：eps 缩小 100 倍，剩余量约缩小 1e4 倍
    r = [out[e]["max_remainder"] for e in sorted(out)]
    assert r[0] <= r[-1] * 1e-2 + 1e-12


def test_taylor_check_damped():
    A, b = _well_conditioned_batch(seed=11)
    out = taylor_check(A, b, damping=1e-3, epsilons=(1e-6, 1e-7))
    assert out[1e-6]["max_remainder"] < TOL
    assert out[1e-6]["n_excluded_rank_deficient"] == 0
    assert out[1e-6]["n_excluded"] == 0


def test_taylor_check_excludes_rank_deficient():
    A, b, tags = make_mixed_systems()
    out = taylor_check(A, b, epsilons=(1e-5,))
    res = out[1e-5]
    assert res["n_excluded_rank_deficient"] >= 2  # 秩亏 + 零矩阵样本
    assert res["n_checked"] + res["n_excluded"] == len(tags)


def test_rank_deficient_matches_lstsq():
    A, b, tags = make_mixed_systems()
    i = tags.index("rank-deficient")
    x = solve_batch(A[i], b[i])
    x_ref = np.linalg.lstsq(A[i], b[i], rcond=None)[0]
    assert _rel_err(x, x_ref) < 1e-8
    # 最小范数性质
    assert np.linalg.norm(x) <= np.linalg.norm(x_ref) * (1 + 1e-8)


def test_singular_and_zero_system():
    A, b, tags = make_mixed_systems()
    x = solve_batch(A, b)
    i0 = tags.index("singular-zero")
    iz = tags.index("zero-system")
    assert np.all(np.isfinite(x))
    assert np.linalg.norm(x[i0]) == 0.0  # 零矩阵的最小范数解
    assert np.linalg.norm(x[iz]) == 0.0
    # 梯度不应发散
    g = np.ones_like(x)
    _, cache = solve_batch(A, b, return_cache=True)
    gA, gb = solve_batch_vjp(A, b, x, g, cache)
    assert np.all(np.isfinite(gA)) and np.all(np.isfinite(gb))


def test_zero_damping_boundary():
    A, b, _ = make_mixed_systems()
    x0 = solve_batch(A, b, damping=0.0)
    x_tiny = solve_batch(A, b, damping=1e-30)
    _, _, tags = make_mixed_systems()
    well = np.array([t.startswith("cond=1e+01") for t in tags])
    assert _rel_err(x_tiny[well], x0[well]) < TOL
    with pytest.raises(ValueError):
        solve_batch(A, b, damping=-1.0)


def test_extreme_scale_accuracy():
    A, b, tags = make_mixed_systems()
    i = tags.index("extreme-scale")
    x = solve_batch(A[i], b[i])
    rep = sensitivity_report(A[i], b[i], x)
    assert rep["rel_residual"].item() < 1e-8
    # 与混批执行一致
    xb = solve_batch(A, b)[i]
    assert _rel_err(xb, x) < TOL


def test_damped_forward_matches_normal_equations():
    rng = np.random.default_rng(3)
    n = 6
    A = rng.standard_normal((4, n, n)) + n * np.eye(n)
    b = rng.standard_normal((4, n))
    delta = 1e-2
    x = solve_batch(A, b, damping=delta)
    H = A.transpose(0, 2, 1) @ A + delta * np.eye(n)
    x_ref = np.linalg.solve(H, np.einsum("bij,bj->bi", A.transpose(0, 2, 1), b))
    assert _rel_err(x, x_ref) < 1e-8


def test_rectangular_systems():
    rng = np.random.default_rng(4)
    A = rng.standard_normal((3, 10, 6))  # 超定
    b = rng.standard_normal((3, 10))
    x = solve_batch(A, b)
    x_ref = np.stack([np.linalg.lstsq(A[i], b[i], rcond=None)[0] for i in range(3)])
    assert _rel_err(x, x_ref) < 1e-8


def test_torch_bridge_gradcheck():
    torch = pytest.importorskip("torch")
    from sciml_batch_solve import batched_linear_solve

    rng = np.random.default_rng(5)
    n = 5
    A_np = rng.standard_normal((3, n, n)) + n * np.eye(n)
    b_np = rng.standard_normal((3, n))
    for damping in (0.0, 1e-3):
        A = torch.tensor(A_np, dtype=torch.float64, requires_grad=True)
        b = torch.tensor(b_np, dtype=torch.float64, requires_grad=True)

        def fn(A_, b_):
            return batched_linear_solve(A_, b_, damping=damping)

        assert torch.autograd.gradcheck(fn, (A, b), raise_exception=True)


def test_torch_bridge_consistency_with_numpy():
    torch = pytest.importorskip("torch")
    from sciml_batch_solve import batched_linear_solve

    A, b, _ = make_mixed_systems()
    At = torch.tensor(A, dtype=torch.float64, requires_grad=True)
    bt = torch.tensor(b, dtype=torch.float64, requires_grad=True)
    x = batched_linear_solve(At, bt)
    x_np = solve_batch(A, b)
    assert _rel_err(x.detach().numpy(), x_np) < TOL

    g = torch.ones_like(x)
    x.backward(g)
    _, cache = solve_batch(A, b, return_cache=True)
    gA, gb = solve_batch_vjp(A, b, x_np, np.ones_like(x_np), cache)
    assert _rel_err(At.grad.numpy(), gA) < TOL
    assert _rel_err(bt.grad.numpy(), gb) < TOL
