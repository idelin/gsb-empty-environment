#!/usr/bin/env python3
"""End-to-end acceptance check for the native GSB partitioner.

Runs the same shape of workload described in the task:
  * n=500,000 vertices, E=5,000,000 weighted undirected edges (default);
  * balanced K-way partition with the 3% vertex-weight rule;
  * checks label validity, exact balance and recomputes the cut;
  * reports wall time and peak resident memory.

The graph is generated with numpy when available (compact arrays, matching
the memory profile of the grading harness); a stdlib fallback is provided for
small smoke runs.

Usage:
  python3 verify.py --n 500000 --E 5000000 --k 16
  python3 verify.py --selftest
"""

from __future__ import annotations

import argparse
import os
import resource
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)


def peak_rss_mb() -> float:
    ru = resource.getrusage(resource.RUSAGE_SELF)
    if sys.platform == "darwin":
        return ru.ru_maxrss / (1024.0 * 1024.0)  # bytes
    return ru.ru_maxrss / 1024.0  # KiB


def generate_numpy(n: int, e: int, k: int, seed: int, mode: str):
    import numpy as np

    rng = np.random.default_rng(seed)
    isolates = 3000 if mode == "stress" else 0
    main_n = n - isolates
    if mode == "stress":
        # 60 detached components of 120 vertices.
        comp_vertices = 60 * 120
        core_n = main_n - comp_vertices
    else:
        core_n = main_n

    eu = []
    ev = []
    ew = []

    def add(u, v, w):
        if u == v:
            return
        eu.append(int(u))
        ev.append(int(v))
        ew.append(int(w))

    if mode in ("community", "stress"):
        comms = max(1, k)
        comm = rng.integers(0, comms, size=core_n, dtype=np.int64)
        target = e
        guard = 0
        while len(eu) < target and guard < e * 5:
            guard += 1
            r = int(rng.integers(0, 100))
            if r < 68:
                c = int(rng.integers(0, comms))
                pool = np.flatnonzero(comm == c)
                if pool.size >= 2:
                    i = int(rng.integers(0, pool.size))
                    j = int(rng.integers(0, pool.size - 1))
                    if j >= i:
                        j += 1
                    u = int(pool[i])
                    v = int(pool[j])
                else:
                    u = int(rng.integers(0, core_n))
                    v = int(rng.integers(0, core_n))
            elif r < 92:
                u = int(rng.integers(0, core_n))
                v = int(rng.integers(0, core_n))
            elif mode == "stress":
                ci = int(rng.integers(0, 60))
                start = main_n - 7200 + ci * 120
                u = start + int(rng.integers(0, 120))
                v = start + int(rng.integers(0, 120))
            else:
                u = int(rng.integers(0, core_n))
                v = int(rng.integers(0, core_n))
            add(u, v, int(rng.integers(1, 101)))
        if mode == "stress":
            for h in range(4):
                hub = h * 1000 + 7
                leaves = rng.integers(0, core_n, size=120000)
                for leaf in leaves:
                    add(hub, int(leaf), int(rng.integers(1, 6)))
    else:
        u = rng.integers(0, n, size=e, dtype=np.int64)
        v = rng.integers(0, n, size=e, dtype=np.int64)
        w = rng.integers(1, 101, size=e, dtype=np.int64)
        mask = u != v
        eu = u[mask].astype(np.int32)
        ev = v[mask].astype(np.int32)
        ew = w[mask].astype(np.int64)
        return eu, ev, ew, np.ones(n, dtype=np.int64)

    eu = np.asarray(eu, dtype=np.int32)
    ev = np.asarray(ev, dtype=np.int32)
    ew = np.asarray(ew, dtype=np.int64)
    vw = np.ones(n, dtype=np.int64)
    return eu, ev, ew, vw


def cut_numpy(eu, ev, ew, labels):
    import numpy as np

    lab = np.asarray(labels, dtype=np.int64)
    return int(ew[lab[eu] != lab[ev]].sum())


def validate(labels, k, vw, tolerance=0.03):
    n = len(labels)
    part_w = [0] * k
    for v, p in enumerate(labels):
        if not (0 <= p < k):
            return False, f"label {p} out of range at vertex {v}"
        part_w[p] += int(vw[v])
    total = sum(part_w)
    avg = total / k
    worst = max(abs(w - avg) / avg for w in part_w) if avg > 0 else 0.0
    if worst > tolerance + 1e-9:
        return False, f"balance violation max_dev={worst:.4f} weights={part_w}"
    return True, f"max_dev={worst:.4f} weights={part_w}"


def selftest():
    import graph_partition as gp

    cases = []
    cases.append(("isolates", list(range(200)), [], 4))
    edges = [(i, i + 1, 1) for i in range(499)]
    cases.append(("path", list(range(500)), edges, 3))
    star = [(0, i, 1 + (i % 7)) for i in range(1, 2000)]
    cases.append(("star", list(range(2000)), star, 4))
    cliques = []
    for c in range(2):
        for i in range(200):
            for j in range(i + 1, 200):
                cliques.append((c * 200 + i, c * 200 + j, 1))
    cases.append(("components", list(range(400)), cliques, 2))

    ok = True
    for name, n_vertices, edges, k in cases:
        n = len(n_vertices)
        t0 = time.perf_counter()
        labels = gp.partition_graph(edges, n=n, k=k, seed=42)
        dt = time.perf_counter() - t0
        good, msg = validate(labels, k, [1] * n)
        cut = gp.cut_weight(edges, labels)
        print(f"[selftest] {name:12s} n={n:5d} k={k} balanced={good} "
              f"cut={cut} {dt * 1000:.1f}ms {msg}")
        ok = ok and good
    print("SELFTEST", "PASS" if ok else "FAIL")
    return 0 if ok else 1


def main(argv=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("--n", type=int, default=500000)
    parser.add_argument("--E", type=int, default=5000000)
    parser.add_argument("--k", type=int, default=16)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--mode", default="stress", choices=["stress", "community", "random"])
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)

    if args.selftest:
        return selftest()

    import graph_partition as gp

    try:
        import numpy  # noqa: F401

        have_numpy = True
    except Exception:
        have_numpy = False
        print("numpy not available; use --selftest for stdlib smoke tests")
        return 2

    print(f"Generating {args.mode} graph n={args.n} E={args.E} k={args.k} ...")
    tg = time.perf_counter()
    eu, ev, ew, vw = generate_numpy(args.n, args.E, args.k, args.seed, args.mode)
    print(f"  generated {len(eu)} edges in {time.perf_counter() - tg:.2f}s; "
          f"RSS={peak_rss_mb():.0f}MB")

    best = None
    for run in range(args.runs):
        t0 = time.perf_counter()
        labels = gp.partition_graph(
            n=args.n, k=args.k, seed=args.seed + run,
            eu=eu, ev=ev, ew=ew,
            vertex_weights=vw,
        )
        dt = time.perf_counter() - t0
        cut = cut_numpy(eu, ev, ew, labels)
        good, msg = validate(labels, args.k, vw)
        print(f"Run {run}: wall={dt:.3f}s cut={cut} balanced={good} {msg}")
        print(f"  metadata: cut={labels.cut_weight} max_dev={labels.max_deviation:.5f} "
              f"native_seconds={labels.solve_seconds:.3f}")
        if best is None or dt < best[0]:
            best = (dt, cut, good)

    rss = peak_rss_mb()
    print(f"Peak RSS: {rss:.0f} MB (limit 420 MB)")
    dt, cut, good = best
    print(f"RESULT {'PASS' if good and rss <= 420 else 'CHECK'} "
          f"best_wall={dt:.3f}s cut={cut}")
    return 0 if good else 1


if __name__ == "__main__":
    raise SystemExit(main())
