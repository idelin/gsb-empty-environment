"""rank_agreement 模块的正确性与契约测试（仅标准库，可直接运行）。

    python3 test_rank_agreement.py
    pytest -q

设置 RUN_PERF=1 时额外运行 100 万 x 32 高并列性能/内存冒烟。
"""

from __future__ import annotations

import math
import os
import random
import sys
import time

import rank_agreement as ra


# ---------- 独立参考实现：midrank Spearman 与 tie-corrected Kendall W ----------

def _midranks(values):
    n = len(values)
    order = sorted(range(n), key=lambda i: values[i])
    ranks = [0.0] * n
    p = 0
    while p < n:
        q = p + 1
        while q < n and values[order[q]] == values[order[p]]:
            q += 1
        avg = (p + 1 + q) / 2.0
        for t in range(p, q):
            ranks[order[t]] = avg
        p = q
    return ranks


def ref_spearman(a, b):
    ra_ = _midranks(a)
    rb = _midranks(b)
    n = len(a)
    mu = (n + 1) / 2.0
    xa = [r - mu for r in ra_]
    xb = [r - mu for r in rb]
    cov = math.fsum(x * y for x, y in zip(xa, xb))
    qa = math.fsum(x * x for x in xa)
    qb = math.fsum(x * x for x in xb)
    return cov / math.sqrt(qa * qb)


def ref_kendall_w(columns):
    d = len(columns)
    n = len(columns[0])
    rank_sums = [0.0] * n
    tie_correction = 0
    for col in columns:
        ranks = _midranks(col)
        for i, r in enumerate(ranks):
            rank_sums[i] += r
        freq = {}
        for v in col:
            freq[v] = freq.get(v, 0) + 1
        for t in freq.values():
            tie_correction += t * t * t - t
    mean = d * (n + 1) / 2.0
    numerator = 12.0 * math.fsum((s - mean) ** 2 for s in rank_sums)
    denominator = d * d * (n ** 3 - n) - d * tie_correction
    return numerator / denominator


# ---------- 基础性质 ----------

def test_perfect_and_anti():
    x = [1, 1, 2, 3, 3, 3, 4]
    y = [10, 10, 20, 30, 30, 30, 40]
    result = ra.compute_rank_agreement([[a, b] for a, b in zip(x, y)])
    assert result.matrix[0][1] == 1.0
    assert result.matrix[1][0] == 1.0
    assert result.matrix[0][0] == result.matrix[1][1] == 1.0
    assert result.agreement == 1.0

    # 并列分组大小严格反转的完美反单调对（8 行）
    anti = [
        [0, 3], [1, 2], [1, 2], [2, 1],
        [2, 1], [2, 1], [3, 0], [3, 0],
    ]
    result2 = ra.compute_rank_agreement(anti)
    assert result2.matrix[0][1] == -1.0
    assert result2.agreement == 0.0
    assert abs(result2.matrix[0][1] - ref_spearman(
        [row[0] for row in anti], [row[1] for row in anti]
    )) <= 1e-12


def test_known_tie_values():
    x = [1, 1, 2, 3, 3, 3, 4]
    y = [4, 3, 3, 2, 2, 1, 1]
    result = ra.compute_rank_agreement([[a, b] for a, b in zip(x, y)], backend="pure")
    expected = ref_spearman(x, y)
    assert abs(result.matrix[0][1] - expected) <= 1e-12
    assert abs(result.agreement - ref_kendall_w([x, y])) <= 1e-12


def test_constant_column_degenerate():
    rows = [
        [0, 7, 3],
        [1, 7, 2],
        [1, 7, 2],
        [2, 7, 1],
        [2, 7, 1],
        [2, 7, 1],
        [3, 7, 0],
        [3, 7, 0],
    ]
    result = ra.compute_rank_agreement(rows)
    assert result.degenerate == (False, True, False)
    assert result.degenerate_columns == (1,)
    assert result.matrix[0][1] == 0.0
    assert result.matrix[1][2] == 0.0
    for i in range(3):
        assert result.matrix[i][i] == 1.0
        for j in range(3):
            assert -1.0 <= result.matrix[i][j] <= 1.0
    assert 0.0 <= result.agreement <= 1.0


def test_random_matches_reference_and_bounds():
    rng = random.Random(1234)
    for n, d, k in [(500, 8, 3), (800, 16, 5), (300, 32, 10), (400, 64, 4)]:
        columns = []
        for _ in range(d):
            columns.append([rng.randrange(k) for _ in range(n)])
        rows = [list(row) for row in zip(*columns)]
        result = ra.compute_rank_agreement(rows)
        pure = ra.compute_rank_agreement(rows, backend="pure")
        assert result.dim == d and result.n == n
        for j in range(d):
            assert result.matrix[j][j] == 1.0
            for kk in range(j + 1, d):
                rho = result.matrix[j][kk]
                assert result.matrix[j][kk] == result.matrix[kk][j]
                assert -1.0 <= rho <= 1.0
                expected = ref_spearman(columns[j], columns[kk])
                assert abs(rho - expected) <= 1e-10, (j, kk, rho, expected)
                assert abs(pure.matrix[j][kk] - rho) <= 1e-12
        assert 0.0 <= result.agreement <= 1.0
        assert abs(result.agreement - ref_kendall_w(columns)) <= 1e-10
        assert abs(pure.agreement - result.agreement) <= 1e-12


def test_continuous_columns():
    rng = random.Random(7)
    columns = [[rng.random() * 1e6 for _ in range(2000)] for _ in range(5)]
    rows = [list(row) for row in zip(*columns)]
    result = ra.compute_rank_agreement(rows)
    for j in range(5):
        for k in range(j + 1, 5):
            expected = ref_spearman(columns[j], columns[k])
            assert abs(result.matrix[j][k] - expected) <= 1e-10


def test_monotone_transform_invariance():
    rng = random.Random(2026)
    base = [rng.randrange(8) for _ in range(3000)]
    other = [rng.randrange(5) for _ in range(3000)]
    baseline = ra.compute_rank_agreement([[a, b] for a, b in zip(base, other)])
    transforms = [
        lambda v: math.exp(v * 0.5),
        lambda v: v + 1_000_000_000,
        lambda v: v * 1_000_003 + 12_345_678,
        lambda v: float(v) * 0.125,
    ]
    for fn in transforms:
        transformed = [fn(v) for v in base]
        result = ra.compute_rank_agreement(
            [[a, b] for a, b in zip(transformed, other)]
        )
        assert result.matrix[0][1] == baseline.matrix[0][1]
        assert result.agreement == baseline.agreement
        result2 = ra.compute_rank_agreement(
            [[a, fn(b)] for a, b in zip(base, other)]
        )
        assert result2.matrix[0][1] == baseline.matrix[0][1]


def test_chunk_equals_full_and_permutation():
    rng = random.Random(99)
    n, d = 5000, 12
    rows = [[rng.randrange(6) for _ in range(d)] for _ in range(n)]
    full = ra.compute_rank_agreement(rows)

    agg = ra.RankAgreementAggregator(dim=d)
    for start in range(0, n, 37):
        agg.add_chunk(rows[start : start + 37])
    chunked = agg.finish()
    max_diff = max(
        abs(chunked.matrix[j][k] - full.matrix[j][k])
        for j in range(d)
        for k in range(d)
    )
    assert max_diff <= 1e-12, max_diff
    assert abs(chunked.agreement - full.agreement) <= 1e-12

    perm = list(range(n))
    rng.shuffle(perm)
    permuted = ra.compute_rank_agreement([rows[i] for i in perm])
    for j in range(d):
        for k in range(j + 1, d):
            assert abs(permuted.matrix[j][k] - full.matrix[j][k]) <= 1e-10
    assert abs(permuted.agreement - full.agreement) <= 1e-10


def test_columnar_and_merge():
    rng = random.Random(5)
    n, d = 2000, 6
    columns = [[rng.randrange(4) for _ in range(n)] for _ in range(d)]
    result = ra.compute_rank_agreement(columns, columns=True)
    rows = [list(row) for row in zip(*columns)]
    row_result = ra.compute_rank_agreement(rows)
    assert max(
        abs(result.matrix[j][k] - row_result.matrix[j][k])
        for j in range(d) for k in range(d)
    ) <= 1e-12

    agg1 = ra.RankAgreementAggregator(dim=d)
    agg2 = ra.RankAgreementAggregator(dim=d)
    half = n // 2
    agg1.add_columns([col[:half] for col in columns])
    agg2.add_columns([col[half:] for col in columns])
    merged = agg1.merge(agg2).finish()
    assert max(
        abs(merged.matrix[j][k] - result.matrix[j][k])
        for j in range(d) for k in range(d)
    ) <= 1e-12
    assert abs(merged.agreement - result.agreement) <= 1e-12


def test_dimension_mismatch_raises():
    try:
        ra.compute_rank_agreement([[1, 2, 3], [1, 2]])
    except ra.RankAgreementError:
        pass
    else:
        raise AssertionError("expected RankAgreementError for ragged rows")

    agg = ra.RankAgreementAggregator(dim=3)
    agg.add_chunk([[1, 2, 3]])
    try:
        agg.add_chunk([[1, 2, 3, 4]])
    except ra.RankAgreementError:
        pass
    else:
        raise AssertionError("expected RankAgreementError for dim mismatch")

    try:
        ra.compute_rank_agreement([[1, 2], [3, 4]], dim=3)
    except ra.RankAgreementError:
        pass
    else:
        raise AssertionError("expected RankAgreementError for declared dim")


def test_non_finite_raises():
    for bad in (float("nan"), float("inf"), float("-inf")):
        try:
            ra.compute_rank_agreement([[1.0, 2.0], [bad, 3.0], [4.0, 5.0]])
        except ra.RankAgreementError:
            pass
        else:
            raise AssertionError("expected RankAgreementError for {}".format(bad))


def test_result_dict_jsonable():
    result = ra.compute_rank_agreement([[1, 2], [2, 3], [3, 4]])
    payload = result.to_dict()
    import json
    json.dumps(payload, allow_nan=False)
    assert payload["dim"] == 2


def test_agreement_methods():
    rows = [[i, (i * 3) % 7] for i in range(50)]
    w = ra.agreement_coefficient(rows, method="kendall_w")
    mapped = ra.agreement_coefficient(rows, method="mean_spearman")
    assert 0.0 <= w <= 1.0 and 0.0 <= mapped <= 1.0
    matrix = ra.rank_correlation_matrix(rows)
    assert matrix == ra.spearman_matrix(rows)


def test_perf_1m_32_optional():
    if os.environ.get("RUN_PERF") != "1":
        return
    n, d = 1_000_000, 32
    rng = random.Random(1)

    def draw():
        roll = rng.random()
        if roll < 0.46:
            return 0
        if roll < 0.82:
            return 1
        if roll < 0.92:
            return 2
        if roll < 0.97:
            return 3
        return 4 + rng.randrange(4)

    agg = ra.RankAgreementAggregator(dim=d)
    feed_elapsed = 0.0
    for start_row in range(0, n, 50_000):
        chunk = [[draw() for _ in range(d)] for _ in range(50_000)]
        feed_start = time.perf_counter()
        agg.add_chunk(chunk)
        feed_elapsed += time.perf_counter() - feed_start
    finish_start = time.perf_counter()
    result = agg.finish()
    finish_elapsed = time.perf_counter() - finish_start
    elapsed = feed_elapsed + finish_elapsed
    assert len(result.matrix) == d
    assert all(result.matrix[i][i] == 1.0 for i in range(d))
    print("PERF total={:.3f}s feed={:.3f}s finish={:.3f}s W={:.6f}".format(
        elapsed, feed_elapsed, finish_elapsed, result.agreement
    ))
    assert elapsed < 1.5, "performance target missed: {:.3f}s".format(elapsed)


_TESTS = [
    value
    for name, value in sorted(globals().items())
    if name.startswith("test_") and callable(value)
]


def main() -> int:
    failures = 0
    for test in _TESTS:
        try:
            test()
        except Exception as exc:  # noqa: BLE001
            failures += 1
            print("FAIL", test.__name__, "->", repr(exc))
        else:
            print("PASS", test.__name__)
    print("{}/{} passed".format(len(_TESTS) - failures, len(_TESTS)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
