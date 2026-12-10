"""Correctness and contract tests for the cosjoin Python package.

Run:  python -m pytest tests/ -q
These tests use a small numpy brute-force oracle and cover zero vectors,
exact duplicates, perturbed near-duplicates, hot dimensions, float32
inputs, multiple input forms and the file CLI.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

cosjoin = pytest.importorskip("cosjoin")
from cosjoin import find_similar_pairs, find_edge_arrays, join_csr  # noqa: E402


def _normalize(rows):
    out = []
    for row in rows:
        norm = np.sqrt(sum(w * w for _, w in row))
        out.append(sorted((d, w / norm) for d, w in row))
    return out


def _to_csr(rows, dim):
    indptr = [0]
    indices, data = [], []
    for row in rows:
        for d, w in row:
            indices.append(d)
            data.append(w)
        indptr.append(len(indices))
    return (
        np.asarray(indptr, dtype=np.int32),
        np.asarray(indices, dtype=np.int32),
        np.asarray(data, dtype=np.float64),
        len(rows),
        dim,
    )


def _brute(rows, dim, threshold):
    norms = [np.sqrt(sum(w * w for _, w in r)) for r in rows]
    expected = []
    for i in range(len(rows)):
        if norms[i] == 0:
            continue
        di = dict(rows[i])
        for j in range(i + 1, len(rows)):
            if norms[j] == 0:
                continue
            dj = dict(rows[j])
            dot = sum(w * dj.get(d, 0.0) for d, w in rows[i])
            sim = dot / (norms[i] * norms[j])
            if sim >= threshold:
                expected.append((i, j, sim))
    return sorted(expected, key=lambda e: (e[0], e[1]))


def _case_rows():
    rng = np.random.default_rng(7)
    dim = 60
    rows = []
    # Random sparse background vectors with a shared hot dimension 0.
    for _ in range(200):
        feats = [(0, float(rng.uniform(0.05, 0.3)))]
        for d in rng.choice(np.arange(1, dim), size=12, replace=False):
            feats.append((int(d), float(rng.uniform(0.4, 1.6))))
        rows.append(feats)
    rows = _normalize(rows)
    # Exact duplicate cluster: rows 0,1,2 identical.
    rows[1] = list(rows[0])
    rows[2] = list(rows[0])
    # Perturbed near-duplicate of row 30.
    base = dict(rows[30])
    perturbed = []
    for d, w in rows[30]:
        perturbed.append((d, w * float(rng.uniform(0.97, 1.03))))
    perturbed.append((59, 0.08))
    rows.append(_normalize([perturbed])[0])
    # Zero vectors.
    rows.append([])
    rows.append([])
    return rows, dim


@pytest.mark.parametrize("threshold", [0.85, 0.9, 1.0])
def test_matches_brute_force_csr(threshold):
    rows, dim = _case_rows()
    csr = _to_csr(rows, dim)
    got = find_similar_pairs(csr, threshold)
    expected = _brute(rows, dim, threshold)
    assert [(i, j) for i, j, _ in got] == [(i, j) for i, j, _ in expected]
    for (gi, gj, gs), (ei, ej, es) in zip(got, expected):
        assert (gi, gj) == (ei, ej)
        assert abs(gs - es) <= 1e-10


def test_zero_vectors_produce_no_edges():
    csr = (
        np.array([0, 0, 3], dtype=np.int32),
        np.array([0, 1, 2], dtype=np.int32),
        np.array([1.0, 0.0, 1.0], dtype=np.float64),
        2,
        3,
    )
    edges = find_similar_pairs(csr, 0.85)
    assert edges == []


def test_exact_duplicates_score_one():
    rows = [[(0, 0.6), (1, 0.8)], [(0, 0.6), (1, 0.8)], []]
    csr = _to_csr(rows, 2)
    edges = find_similar_pairs(csr, 0.85)
    assert len(edges) == 1
    i, j, score = edges[0]
    assert (i, j) == (0, 1)
    assert abs(score - 1.0) < 1e-12


def test_accepts_scipy_and_row_sequences():
    scipy_sparse = pytest.importorskip("scipy.sparse")
    rows, dim = _case_rows()
    csr = _to_csr(rows, dim)
    from cosjoin import coerce_csr

    matrix = scipy_sparse.csr_matrix(
        (csr[2], csr[1], csr[0]), shape=(csr[3], csr[4])
    )
    a = find_similar_pairs(matrix, 0.85)
    b = find_similar_pairs(rows, 0.85)
    assert [(i, j) for i, j, _ in a] == [(i, j) for i, j, _ in b]

    arrays = find_edge_arrays(csr, 0.85)
    assert arrays[0].dtype == np.int64 and arrays[2].dtype == np.float64
    edge_set = join_csr(csr, 0.85)
    assert edge_set.stats["engine_version"].startswith("cosjoin-native")


def test_float32_input_within_tolerance():
    rows, dim = _case_rows()
    indptr, indices, data, n, d = _to_csr(rows, dim)
    result = join_csr((indptr, indices, data.astype(np.float32), n, d), 0.85)
    expected = _brute(rows, 0.85)
    assert len(result) == len(expected)
    for _, _, score in result:
        assert score >= 0.85 - 1e-7


def test_cli_jsonl_roundtrip(tmp_path: Path):
    rows, dim = _case_rows()
    input_path = tmp_path / "in.jsonl"
    with input_path.open("w", encoding="utf-8") as handle:
        for row in rows:
            handle.write(json.dumps({"vector": {str(d): w for d, w in row}}) + "\n")
    output_path = tmp_path / "edges.jsonl"
    env = dict(os.environ)
    root = Path(__file__).resolve().parents[1]
    proc = subprocess.run(
        [sys.executable, "-m", "cosjoin", "-i", str(input_path),
         "-o", str(output_path), "-t", "0.85"],
        cwd=str(root), env=env, capture_output=True, text=True,
    )
    assert proc.returncode == 0, proc.stderr
    records = [json.loads(line) for line in output_path.read_text().splitlines()]
    expected = _brute(rows, dim, 0.85)
    assert [(r["i"], r["j"]) for r in records] == [(i, j) for i, j, _ in expected]
