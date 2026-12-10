"""End-to-end benchmark for the cosjoin Python package.

Examples:
    # Full 500k run against an .npz dataset:
    python bench/bench_python.py -i bench/data500k.npz -t 0.85 \
        -o bench/candidate_edges.jsonl

    # Small in-process correctness check against a numpy brute-force oracle:
    python bench/bench_python.py --check-small
"""

from __future__ import annotations

import argparse
import json
import resource
import sys
import time
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import cosjoin  # noqa: E402
from cosjoin import find_similar_pairs, join_csr  # noqa: E402
from cosjoin.io import load_csr, save_edges  # noqa: E402


def peak_rss_mb() -> float:
    value = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return value / (1024.0 * 1024.0) if sys.platform == "darwin" else value / 1024.0


def check_small() -> int:
    rng = np.random.default_rng(0)
    n, dim, threshold = 3000, 5000, 0.85
    rows = []
    for i in range(n):
        feats = [(0, float(rng.uniform(0.05, 0.3)))]
        for d in rng.choice(np.arange(1, dim), size=30, replace=False):
            feats.append((int(d), float(rng.uniform(0.4, 1.6))))
        norm = np.sqrt(sum(w * w for _, w in feats))
        rows.append(sorted((d, w / norm) for d, w in feats))
    # Exact duplicate cluster and a zero vector.
    rows[11] = list(rows[10])
    rows[12] = list(rows[10])
    rows[13] = list(rows[10])
    rows[20] = []

    t0 = time.perf_counter()
    got = find_similar_pairs(rows, threshold)
    native_time = time.perf_counter() - t0

    norms = [np.sqrt(sum(w * w for _, w in row)) for row in rows]
    expected = []
    for i in range(n):
        if norms[i] == 0:
            continue
        di = dict(rows[i])
        for j in range(i + 1, n):
            if norms[j] == 0:
                continue
            dj = dict(rows[j])
            dot = sum(w * dj.get(d, 0.0) for d, w in rows[i])
            sim = dot / (norms[i] * norms[j])
            if sim >= threshold:
                expected.append((i, j, sim))
    expected.sort(key=lambda e: (e[0], e[1]))

    pair_match = [(i, j) for i, j, _ in got] == [(i, j) for i, j, _ in expected]
    max_diff = max((abs(g[2] - e[2]) for g, e in zip(got, expected)), default=0.0)
    print(f"check-small: got={len(got)} expected={len(expected)} "
          f"pair_match={pair_match} max_score_diff={max_diff:.3e} "
          f"api_time={native_time:.3f}s rss={peak_rss_mb():.1f}MB")
    return 0 if pair_match and max_diff <= 1e-10 else 1


def run_file(input_path: str, threshold: float, output: str | None) -> int:
    t_load0 = time.perf_counter()
    csr = load_csr(input_path)
    t_load = time.perf_counter() - t_load0
    n = csr[3]
    nnz = int(csr[1].size)
    print(f"Loaded {input_path}: n={n} nnz={nnz} load={t_load:.3f}s rss={peak_rss_mb():.1f}MB",
          flush=True)

    t0 = time.perf_counter()
    edges = join_csr(csr, threshold)
    wall = time.perf_counter() - t0
    stats = edges.stats
    print(f"cosjoin: edges={len(edges)} join={stats.get('join_seconds'):.3f}s "
          f"api_wall={wall:.3f}s total_incl_load={t_load + wall:.3f}s "
          f"peak_rss={peak_rss_mb():.1f}MB")
    print(f"stats: candidates={stats['candidates']} touches={stats['touches']} "
          f"bound_rejected={stats['bound_rejected']} survived={stats['bound_survived']} "
          f"build={stats['build_seconds']:.3f}s engine={stats['engine_version']}")

    if output:
        save_edges(output, edges)
        print(f"Wrote {output}")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", "-i", default=None)
    parser.add_argument("--output", "-o", default=None)
    parser.add_argument("--threshold", "-t", type=float, default=0.85)
    parser.add_argument("--check-small", action="store_true")
    args = parser.parse_args(argv)
    if args.check_small:
        return check_small()
    if not args.input:
        parser.error("--input or --check-small is required")
    return run_file(args.input, args.threshold, args.output)


if __name__ == "__main__":
    raise SystemExit(main())
