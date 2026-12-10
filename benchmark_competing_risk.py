"""Reproducible performance and memory smoke benchmark.

Run::

    python3 benchmark_competing_risk.py

The default workload uses 500,000 subjects, eight failure causes, three
groups, right censoring, delayed entry, and heavily tied integer times.
"""

from __future__ import annotations

import random
import resource
import time
import sys

from competing_risk import analyze_arrays


def main() -> None:
    sample_count = 500_000
    cause_count = 8
    group_count = 3
    rng = random.Random(20261210)

    times = [float(rng.randint(1, 240)) for _ in range(sample_count)]
    causes = [
        0 if rng.random() < 0.18 else rng.randint(1, cause_count)
        for _ in range(sample_count)
    ]
    groups = [rng.randrange(group_count) for _ in range(sample_count)]
    entries = [
        0.0
        if rng.random() < 0.92
        else float(rng.randint(0, max(0, int(event_time) - 1)))
        for event_time in times
    ]

    started = time.perf_counter()
    result = analyze_arrays(times, causes, groups, entries)
    elapsed = time.perf_counter() - started
    max_rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    rss_divisor = 1024.0 * 1024.0 if sys.platform == "darwin" else 1024.0
    max_rss_mb = max_rss / rss_divisor

    final_error = result.conservation_error
    print(f"samples={sample_count} causes={cause_count} groups={group_count}")
    print(f"elapsed={elapsed:.3f}s fit_reported={result.elapsed_seconds:.3f}s")
    print(f"peak_rss={max_rss_mb:.1f} MiB (ru_maxrss={max_rss})")
    print(f"conservation_error={final_error:.3e}")
    print("final CIF totals:", {
        cause: round(float(table.cif[-1]), 12)
        for cause, table in result.overall.items()
    })
    for cause, test in result.tests.items():
        print(f"Gray cause={cause}: chi2={test.statistic:.6f} df={test.df} p={test.p_value:.6g}")

    if elapsed > 1.2:
        raise SystemExit(f"performance target missed: {elapsed:.3f}s > 1.2s")
    if max_rss_mb > 200.0:
        raise SystemExit(f"memory target missed: {max_rss_mb:.1f} MiB > 200 MiB")
    if final_error > 1e-12:
        raise SystemExit(f"conservation invariant failed: {final_error:.3e}")


if __name__ == "__main__":
    main()
