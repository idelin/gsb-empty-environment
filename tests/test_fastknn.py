"""Pytest coverage for the fastknn deliverable (edge cases + exact recall)."""

import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import fastknn
from fastknn import FastKNN, knn_search, brute_force_topk


def test_native_library_loads():
    assert fastknn._native.native_available()
    assert "fastknn" in fastknn._native.version_string()


def test_zero_vectors_tie_index_order():
    base = np.zeros((64, 128), dtype=np.float32)
    q = np.zeros((1, 128), dtype=np.float32)
    for metric in ("ip", "l2"):
        idx = knn_search(base, q, k=10, metric=metric)
        assert idx.shape == (1, 10)
        assert idx.dtype == np.int64
        assert np.array_equal(idx[0], np.arange(10, dtype=np.int64))


def test_duplicate_groups_and_tie_break():
    rng = np.random.default_rng(123)
    base = rng.standard_normal((24, 128), dtype=np.float32) * 0.01
    q = np.ones((1, 128), dtype=np.float32)
    for i in (0, 5, 10):
        base[i] = 1.0
    for i in (1, 6):
        base[i, :64] = 1.0
    expect = np.array([0, 5, 10, 1, 6], dtype=np.int64)
    for metric in ("ip", "l2"):
        idx = knn_search(base, q, k=6, metric=metric)[0]
        assert np.array_equal(idx[:5], expect), (metric, idx)


def test_exact_cross_group_tie():
    base = np.zeros((32, 128), dtype=np.float32)
    q = np.ones((1, 128), dtype=np.float32)
    base[2, 0] = 100.0
    base[7, 0], base[7, 1] = 2.0, 3.0
    base[8, 0], base[8, 1] = 1.0, 4.0
    idx = knn_search(base, q, k=3, metric="ip")[0]
    assert idx.tolist() == [2, 7, 8]


def test_k_greater_than_n():
    rng = np.random.default_rng(0)
    base = rng.standard_normal((3, 128), dtype=np.float32)
    q = rng.standard_normal((1, 128), dtype=np.float32)
    idx = knn_search(base, q, k=100, metric="ip")
    ref = brute_force_topk(base, q, k=100, metric="ip")
    assert idx.shape == (1, 3)
    assert np.array_equal(idx, ref)


def test_random_recall_set_100_percent():
    rng = np.random.default_rng(20261211)
    n, m, k = 20_000, 64, 100
    base = rng.standard_normal((n, 128), dtype=np.float32)
    queries = rng.standard_normal((m, 128), dtype=np.float32)
    for metric in ("ip", "l2"):
        pred = knn_search(base, queries, k=k, metric=metric)
        ref = brute_force_topk(base, queries, k=k, metric=metric)
        hits = sum(len(set(p.tolist()) & set(r.tolist())) for p, r in zip(pred, ref))
        assert hits == m * k, metric


def test_class_api_and_aliases():
    rng = np.random.default_rng(5)
    base = rng.standard_normal((1000, 128), dtype=np.float32)
    q = rng.standard_normal((4, 128), dtype=np.float32)
    index = FastKNN(base, metric="ip")
    a = index.search(q, k=20)
    b = knn_search(base, q, k=20, metric="ip")
    assert np.array_equal(a, b)
    idx, val = index.search(q, k=20, return_scores=True)
    assert idx.shape == (4, 20) and val.shape == (4, 20)
    import vector_retrieval as vr
    assert np.array_equal(vr.knn_search(base, q, k=20), b)


def test_non_128_dimension():
    rng = np.random.default_rng(9)
    base = rng.standard_normal((500, 7), dtype=np.float32)
    q = rng.standard_normal((4, 7), dtype=np.float32)
    for metric in ("ip", "l2"):
        pred = knn_search(base, q, k=10, metric=metric)
        ref = brute_force_topk(base, q, k=10, metric=metric)
        hits = sum(len(set(p.tolist()) & set(r.tolist())) for p, r in zip(pred, ref))
        assert hits == 4 * 10, metric
