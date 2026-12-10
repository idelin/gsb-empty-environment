"""Generate a large sparse normalized-vector stress dataset as an .npz.

The layout matches ``scipy.sparse.save_npz`` (keys: data, indices,
indptr, shape) and is directly readable by ``cosjoin.io.load_csr`` and by
the reference baseline.

Example:
    python bench/gen_data.py --n 500000 --dim 200000 --k 44 \
        --hot 5 --seed 20261211 --out bench/data500k.npz
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np


def generate(n=500_000, dim=200_000, k=44, hot_dims=5, hot_prob=0.9,
             zero=300, seed=20261211, distribution="harsh"):
    rng = np.random.default_rng(seed)
    active = np.arange(zero, n, dtype=np.int64)
    n_active = active.size

    if distribution == "uniform":
        base_cols = rng.integers(hot_dims, dim, size=n_active * k)
    else:  # harsh: Zipf-like skew toward the low-id vocabulary
        u = rng.random(n_active * k)
        base_cols = hot_dims + ((dim - hot_dims) * np.power(u, 1.6)).astype(np.int64)
        base_cols = np.clip(base_cols, hot_dims, dim - 1)

    parts_r = [np.repeat(active, k)]
    parts_c = [base_cols.astype(np.int64)]
    parts_d = [rng.uniform(0.4, 1.6, size=n_active * k).astype(np.float64)]

    for h in range(hot_dims):
        mask = rng.random(n_active) < hot_prob
        rows_h = active[mask]
        parts_r.append(rows_h)
        parts_c.append(np.full(rows_h.size, h, dtype=np.int64))
        parts_d.append(rng.uniform(0.05, 0.30, size=rows_h.size))

    rows = np.concatenate(parts_r)
    cols = np.concatenate(parts_c)
    data = np.concatenate(parts_d)

    import scipy.sparse as sp

    matrix = sp.coo_matrix((data, (rows, cols)), shape=(n, dim)).tocsr()
    matrix.sort_indices()

    # L2-normalize every non-zero row via diagonal scaling.
    norm2 = np.add.reduceat(matrix.data ** 2, matrix.indptr[:-1])
    inv_norm = np.zeros(n, dtype=np.float64)
    nonzero_rows = norm2 > 0
    inv_norm[nonzero_rows] = 1.0 / np.sqrt(norm2[nonzero_rows])
    matrix = (sp.diags(inv_norm) @ matrix).tocsr()
    matrix.sort_indices()
    return matrix


def main(argv=None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--n", type=int, default=500_000)
    parser.add_argument("--dim", type=int, default=200_000)
    parser.add_argument("--k", type=int, default=44)
    parser.add_argument("--hot", type=int, default=5)
    parser.add_argument("--hot-prob", type=float, default=0.9)
    parser.add_argument("--zero", type=int, default=300)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--distribution", choices=["uniform", "harsh"], default="harsh")
    parser.add_argument("--out", type=str, default="bench/data500k.npz")
    args = parser.parse_args(argv)

    matrix = generate(
        n=args.n, dim=args.dim, k=args.k, hot_dims=args.hot,
        hot_prob=args.hot_prob, zero=args.zero, seed=args.seed,
        distribution=args.distribution,
    )
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    import scipy.sparse as sp

    sp.save_npz(out, matrix)
    meta = {
        "n": args.n, "dim": args.dim, "nnz": int(matrix.nnz),
        "seed": args.seed, "distribution": args.distribution,
        "hot_dims": args.hot, "zero": args.zero, "threshold": 0.85,
    }
    meta_path = out.with_suffix(".meta.json")
    meta_path.write_text(json.dumps(meta, indent=2), encoding="utf-8")
    print(f"Wrote {out} nnz={matrix.nnz} meta={meta_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
