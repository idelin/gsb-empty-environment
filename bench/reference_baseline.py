"""Reproduction of the legacy scripted block sparse-matmul baseline.

This mirrors the described reference pipeline: split the normalized CSR
matrix into row blocks, materialize each ``block @ X.T`` dense score block
(block=1024 float64 => ~4 GB for n=500k), filter ``score >= threshold``
and keep ``i < j`` edges.  It is provided so the 25x end-to-end target can
be measured on the same machine/data with ``bench/bench_python.py``.

Example:
    python bench/reference_baseline.py -i bench/data500k.npz \
        -o bench/baseline_edges.jsonl -t 0.85 --block 1024
"""

from __future__ import annotations

import argparse
import json
import resource
import sys
import time
from pathlib import Path

import numpy as np


def peak_rss_mb() -> float:
    value = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    return value / (1024.0 * 1024.0) if sys.platform == "darwin" else value / 1024.0


def load_matrix(path: str):
    import scipy.sparse as sp

    matrix = sp.load_npz(path).tocsr()
    matrix.sort_indices()
    return matrix


def run_baseline(matrix, threshold: float, block: int, output: str | None):
    n = matrix.shape[0]
    edge_i: list[np.ndarray] = []
    edge_j: list[np.ndarray] = []
    edge_s: list[np.ndarray] = []
    started = time.perf_counter()
    batches = 0
    for start in range(0, n, block):
        end = min(start + block, n)
        score_block = (matrix[start:end] @ matrix.T).toarray()  # dense B x n
        local_i, local_j = np.where(score_block >= threshold)
        global_i = local_i + start
        mask = global_i < local_j
        if np.any(mask):
            edge_i.append(global_i[mask].astype(np.int64))
            edge_j.append(local_j[mask].astype(np.int64))
            edge_s.append(score_block[local_i[mask], local_j[mask]].astype(np.float64))
        del score_block
        batches += 1
        if batches % 25 == 0:
            print(f"  baseline batch {batches} ({start + block}/{n}) "
                  f"elapsed={time.perf_counter() - started:.1f}s rss={peak_rss_mb():.0f}MB",
                  file=sys.stderr, flush=True)

    elapsed = time.perf_counter() - started
    ii = np.concatenate(edge_i) if edge_i else np.empty(0, np.int64)
    jj = np.concatenate(edge_j) if edge_j else np.empty(0, np.int64)
    ss = np.concatenate(edge_s) if edge_s else np.empty(0, np.float64)
    order = np.lexsort((jj, ii))
    ii, jj, ss = ii[order], jj[order], ss[order]

    if output:
        out = Path(output)
        if out.suffix == ".npz":
            np.savez_compressed(out, i=ii, j=jj, score=ss)
        else:
            with out.open("w", encoding="utf-8") as handle:
                for a, b, s in zip(ii, jj, ss):
                    handle.write(json.dumps({"i": int(a), "j": int(b), "score": float(s)}) + "\n")

    print(f"baseline: n={n} edges={ii.size} batches={batches} "
          f"time={elapsed:.3f}s peak_rss={peak_rss_mb():.1f}MB")
    return ii, jj, ss, elapsed


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", "-i", required=True)
    parser.add_argument("--output", "-o", default=None)
    parser.add_argument("--threshold", "-t", type=float, default=0.85)
    parser.add_argument("--block", "-b", type=int, default=1024)
    args = parser.parse_args(argv)
    matrix = load_matrix(args.input)
    run_baseline(matrix, args.threshold, args.block, args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
