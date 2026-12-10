#!/usr/bin/env python3
"""Dependency-free API smoke tests for the delivered module.

Run:  python3 tests/test_api.py
(numpy is used only when available; all core checks use stdlib inputs.)
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

import graph_partition as gp  # noqa: E402
import gsb_partition  # noqa: E402


FAILURES = []


def check(cond, msg):
    print(("PASS " if cond else "FAIL ") + msg)
    if not cond:
        FAILURES.append(msg)


def assert_balanced(labels, k, weights=None, tol=0.03):
    n = len(labels)
    weights = [1] * n if weights is None else list(weights)
    pw = [0] * k
    for v, p in enumerate(labels):
        assert 0 <= p < k
        pw[p] += weights[v]
    total = sum(pw)
    avg = total / k
    worst = max(abs(w - avg) / avg for w in pw) if avg else 0.0
    return worst <= tol + 1e-9, worst, pw


def test_edge_list_triples():
    edges = [(i, i + 1, 1 + (i % 3)) for i in range(499)]
    labels = gp.partition_graph(edges, k=3, seed=1)
    ok, dev, pw = assert_balanced(labels, 3)
    check(isinstance(labels, list) and len(labels) == 500, "edge triples: labels list length n")
    check(ok, f"edge triples: balanced maxdev={dev:.4f} pw={pw}")
    check(labels.cut_weight > 0 and labels.k == 3, "edge triples: metadata present")
    check(gp.cut_weight(edges, labels) == labels.cut_weight, "edge triples: cut recompute matches")


def test_edge_list_pairs_and_isolates():
    edges = [(0, 1), (1, 2), (2, 3), (3, 4)]
    labels = gp.partition_graph(edges, n=10, k=2, seed=2)
    ok, dev, pw = assert_balanced(labels, 2)
    check(len(labels) == 10 and ok, f"pairs+isolates: balanced pw={pw} dev={dev:.3f}")


def test_adjacency_weighted():
    adj = [
        [(1, 5), (2, 1)],
        [(0, 5), (3, 2)],
        [(0, 1), (3, 9)],
        [(1, 2), (2, 9)],
        [],
    ]
    labels = gp.partition_graph(adj, k=2, seed=3)
    ok, _, pw = assert_balanced(labels, 2)
    check(len(labels) == 5 and ok, f"weighted adjacency: balanced pw={pw}")


def test_star_skew():
    n = 2000
    star = [(0, i, 1 + (i % 7)) for i in range(1, n)]
    labels = gp.partition_graph(star, k=4, seed=4)
    ok, dev, pw = assert_balanced(labels, 4)
    check(ok, f"star skew-degree: balanced maxdev={dev:.4f} pw={pw}")


def test_components():
    edges = []
    for c in range(3):
        base = c * 100
        for i in range(100):
            for j in range(i + 1, 100):
                edges.append((base + i, base + j, 1))
    labels = gp.partition_graph(edges, n=300, k=3, seed=5)
    ok, _, _ = assert_balanced(labels, 3)
    check(ok, "three disconnected cliques: balanced")


def test_vertex_weights():
    edges = [(i, (i * 7 + 1) % 1000, 1) for i in range(5000)]
    vw = [(i % 5) + 1 for i in range(1000)]
    labels = gp.partition_graph(edges, n=1000, k=5, vertex_weights=vw, seed=6)
    ok, dev, pw = assert_balanced(labels, 5, weights=vw)
    check(ok, f"non-uniform vertex weights: balanced maxdev={dev:.4f} pw={pw}")


def test_result_object_and_aliases():
    edges = [(i, i + 1, 1) for i in range(99)]
    result = gp.partition_graph(edges, k=3, seed=7, return_result=True)
    check(isinstance(result, gp.PartitionResult) and len(result) == 100,
          "return_result yields PartitionResult")
    check(list(result) == list(result.labels), "PartitionResult iterates labels")
    for alias in (gsb_partition.partition_graph, gsb_partition.balanced_partition,
                   gsb_partition.kway_partition, gsb_partition.fast_partition,
                   gp.partition):
        lab = alias(edges, k=3, seed=8)
        check(len(lab) == 100, f"alias callable works: {getattr(alias, '__name__', alias)}")


def test_numpy_arrays():
    try:
        import numpy as np
    except Exception:
        print("SKIP numpy array test (numpy not installed)")
        return
    rng = np.random.default_rng(0)
    n, e, k = 5000, 40000, 8
    eu = rng.integers(0, n, size=e, dtype=np.int32)
    ev = rng.integers(0, n, size=e, dtype=np.int32)
    ew = rng.integers(1, 100, size=e, dtype=np.int64)
    labels = gp.partition_graph(n=n, k=k, seed=9, eu=eu, ev=ev, ew=ew)
    ok, dev, pw = assert_balanced(labels, k)
    check(ok, f"numpy buffer arrays: balanced maxdev={dev:.4f}")
    cut = int(ew[np.asarray(labels)[eu] != np.asarray(labels)[ev]].sum())
    check(cut == labels.cut_weight, "numpy path cut matches metadata")


def test_check_balance_helper():
    check(gp.check_balance([0, 0, 1, 1], k=2), "check_balance accepts balanced")
    check(not gp.check_balance([0, 0, 0, 1], k=2), "check_balance rejects imbalanced")


if __name__ == "__main__":
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            print(f"\n== {name} ==")
            fn()
    print("\nAPI TESTS", "PASS" if not FAILURES else f"FAIL ({len(FAILURES)})")
    sys.exit(1 if FAILURES else 0)
