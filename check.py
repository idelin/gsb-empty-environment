#!/usr/bin/env python3
"""End-to-end verification and performance gate for the hftbook engine.

Runs with the standard library only (NumPy is optional):

    python3 check.py

It (1) loads/builds the native core, (2) checks the handcrafted edge
scenario and randomized scenarios against the pure-Python reference at
1e-12, and (3) runs the 10M-event single-core pressure test enforcing
<= 1.1 s replay and <= 350 MiB peak RSS.  Exits non-zero on failure and
writes results/check_report.json.
"""

from __future__ import annotations

import json
import math
import resource
import sys
import time
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))

import hftbook  # noqa: E402
from hftbook import (  # noqa: E402
    N_FEATURES,
    edge_scenario,
    generate_events,
    replay,
    replay_reference,
)

TOL = 1e-12
TIME_LIMIT_S = 1.1
RSS_LIMIT_MIB = 350.0

report: dict = {"checks": [], "metrics": {}}
failures = 0


def record(name: str, ok: bool, detail: str = "") -> bool:
    global failures
    status = "PASS" if ok else "FAIL"
    print(f"[{status}] {name}" + (f" -- {detail}" if detail else ""))
    report["checks"].append({"name": name, "ok": bool(ok), "detail": detail})
    if not ok:
        failures += 1
    return ok


def max_matrix_diff(mat, ref_rows):
    worst = 0.0
    where = None
    for r, row in enumerate(ref_rows):
        for c, expected in enumerate(row):
            got = mat.get(r, c)
            diff = abs(float(got) - float(expected))
            if diff > worst:
                worst = diff
                where = (r, c, got, expected)
    return worst, where


def rss_mib() -> float:
    usage = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if sys.platform == "darwin":
        return usage / (1024.0 * 1024.0)  # macOS: bytes
    return usage / 1024.0  # Linux: KiB


def main() -> int:
    print(f"hftbook {hftbook.__version__} on Python {sys.version.split()[0]} "
          f"({sys.platform})")
    try:
        lib = hftbook.load_native()
        ncols = lib.hft_ncols()
        record("native library loaded", ncols == N_FEATURES,
                f"hft_ncols={ncols}")
    except Exception as exc:  # noqa: BLE001
        record("native library loaded", False, repr(exc))
        traceback.print_exc()
        return 2

    # ---- 1. Handcrafted edge scenario, dense samples ---------------------
    edge = edge_scenario()
    edge_mat = replay(edge, edge.samples)
    edge_ref = replay_reference(edge, edge.samples)
    diff, where = max_matrix_diff(edge_mat, edge_ref)
    record("edge scenario native-vs-reference <= 1e-12", diff <= TOL,
           f"max_abs_diff={diff:.3e} at {where}")

    def cell(row, col):
        return edge_mat.get(row, col)

    record("edge row5 bid1 price/size",
           abs(cell(5, 0) - 100.0) < TOL and abs(cell(5, 10) - 300.0) < TOL,
           f"px={cell(5, 0)} sz={cell(5, 10)}")
    record("edge row5 ask1 price/size",
           abs(cell(5, 20) - 100.001) < TOL and abs(cell(5, 30) - 200.0) < TOL,
           f"px={cell(5, 20)} sz={cell(5, 30)}")
    record("edge row5 imbalance/micro",
           abs(cell(5, 40) - 80.0 / 620.0) < TOL
           and abs(cell(5, 41) - 100.0006) < 1e-10,
           f"imb={cell(5, 40)} micro={cell(5, 41)}")
    record("edge row14 one-sided fallback",
           abs(cell(14, 10) - 60.0) < TOL and cell(14, 30) == 0.0
           and abs(cell(14, 41) - 100.0) < TOL,
           f"bid1sz={cell(14, 10)} ask1sz={cell(14, 30)} micro={cell(14, 41)}")
    record("edge row19 aggregated size 10+35",
           abs(cell(19, 10) - 45.0) < TOL, f"bid1sz={cell(19, 10)}")
    last_row = len(edge.samples) - 1
    zero_ok = all(
        abs(cell(last_row, c)) == 0.0 for c in range(N_FEATURES) if c != 45
    ) and math.isfinite(cell(last_row, 45))
    record("edge final empty-book zero boundaries", zero_ok,
           f"vwap={cell(last_row, 45)}")

    # ---- 2. Randomized dense differential --------------------------------
    small = generate_events(n_events=4000, n_samples=4000,
                            seed=0x123456789ABCDEF0)
    small_mat = replay(small, small.samples)
    small_ref = replay_reference(small, small.samples)
    diff2, where2 = max_matrix_diff(small_mat, small_ref)
    record("random 4k dense native-vs-reference <= 1e-12", diff2 <= TOL,
           f"max_abs_diff={diff2:.3e} at {where2}")

    # ---- 3. Larger sparse differential (100k events, 500 samples) --------
    medium = generate_events(n_events=100_000, n_samples=500,
                             seed=0xABCDEF1234567890)
    medium_mat = replay(medium, medium.samples)
    medium_ref = replay_reference(medium, medium.samples)
    diff3, where3 = max_matrix_diff(medium_mat, medium_ref)
    record("random 100k/500 native-vs-reference <= 1e-12", diff3 <= TOL,
           f"max_abs_diff={diff3:.3e} at {where3}")

    # ---- 4. 10M-event pressure test --------------------------------------
    print("generating 10,000,000 compact events ...")
    t_gen0 = time.perf_counter()
    big = generate_events(n_events=10_000_000, n_samples=2000)
    t_gen1 = time.perf_counter()
    report["metrics"]["generate_10m_seconds"] = round(t_gen1 - t_gen0, 3)
    print(f"generation took {t_gen1 - t_gen0:.2f}s")

    timings = []
    cpu_timings = []
    matrix = None
    for iteration in range(3):
        cpu0 = time.process_time()
        t0 = time.perf_counter()
        matrix = replay(big, big.samples)
        t1 = time.perf_counter()
        cpu1 = time.process_time()
        elapsed = t1 - t0
        timings.append(elapsed)
        cpu_timings.append(cpu1 - cpu0)
        print(f"replay iteration {iteration}: {elapsed:.4f}s "
              f"({10_000_000 / elapsed / 1e6:.1f} M events/s) "
              f"cpu={cpu1 - cpu0:.4f}s")
    best = min(timings)
    rss = rss_mib()
    report["metrics"].update({
        "replay_timings_seconds": [round(t, 4) for t in timings],
        "replay_cpu_seconds": [round(t, 4) for t in cpu_timings],
        "replay_best_seconds": round(best, 4),
        "peak_rss_mib": round(rss, 1),
        "n_samples": len(big.samples),
        "n_features": N_FEATURES,
    })
    record("10M replay <= 1.1s (best of 3 wall)", best <= TIME_LIMIT_S,
           f"best={best:.4f}s limit={TIME_LIMIT_S}s")
    record("peak resident memory <= 350 MiB", rss <= RSS_LIMIT_MIB,
           f"rss={rss:.1f} MiB limit={RSS_LIMIT_MIB}")

    # Sanity: matrix shape and finiteness of the pressure output.
    finite_ok = all(
        math.isfinite(matrix.get(r, c))
        for r in range(min(matrix.n_samples, 50))
        for c in range(N_FEATURES)
    )
    record("pressure matrix finite", finite_ok,
           f"rows={matrix.n_samples} cols={matrix.n_features}")

    out_dir = ROOT / "results"
    out_dir.mkdir(exist_ok=True)
    (out_dir / "check_report.json").write_text(
        json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8"
    )
    print(f"\nreport written to {out_dir / 'check_report.json'}")
    print("RESULT:", "ALL CHECKS PASSED" if failures == 0
          else f"{failures} CHECK(S) FAILED")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
