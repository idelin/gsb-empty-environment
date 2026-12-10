"""Benchmark / verification driver for the hftbook engine.

Runs the deterministic 10M-event day, times the native replay (and optionally
the legacy pure-Python baseline for the 30x speedup figure), measures peak
RSS and writes ``results/bench_python.json``.
"""

from __future__ import annotations

import json
import resource
import sys
import time
from pathlib import Path
from typing import Any

from . import replay
from .legacy import replay_legacy
from .synthetic import generate_events

ROOT = Path(__file__).resolve().parent.parent

# The brief states the existing pure-script object-pool/ordered-dict
# solution needs more than 35 s for a 10M-event day.
DOCUMENTED_LEGACY_SECONDS = 35.0


def rss_mib() -> float:
    usage = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if sys.platform == "darwin":
        return usage / (1024.0 * 1024.0)
    return usage / 1024.0


def _time_native(events, samples, repeats: int) -> tuple[list[float], Any]:
    timings: list[float] = []
    matrix = None
    for _ in range(repeats):
        t0 = time.perf_counter()
        matrix = replay(events, samples)
        timings.append(time.perf_counter() - t0)
    return timings, matrix


def run_benchmark(
    n_events: int = 10_000_000,
    n_samples: int = 2000,
    seed: int = 0x5EED1234ABCDEF01,
    repeats: int = 2,
    include_legacy: bool = False,
    legacy_events: int | None = None,
) -> dict[str, Any]:
    print(f"generating {n_events:,} events / {n_samples} samples ...", flush=True)
    t0 = time.perf_counter()
    events = generate_events(n_events, n_samples, seed=seed)
    gen_s = time.perf_counter() - t0
    print(f"generation in {gen_s:.2f}s", flush=True)

    native_times, matrix = _time_native(events, events.samples, repeats)
    best = min(native_times)
    rss = rss_mib()
    print("native timings:", [round(t, 4) for t in native_times], flush=True)
    print(f"best={best:.4f}s  ({n_events / best / 1e6:.1f} M events/s)  "
          f"rss={rss:.1f} MiB", flush=True)

    result: dict[str, Any] = {
        "n_events": n_events,
        "n_samples": n_samples,
        "generation_seconds": round(gen_s, 3),
        "native_timings_seconds": [round(t, 4) for t in native_times],
        "native_best_seconds": round(best, 4),
        "native_throughput_meps": round(n_events / best / 1e6, 2),
        "peak_rss_mib": round(rss, 1),
        "time_gate_1_1s": best <= 1.1,
        "memory_gate_350mib": rss <= 350.0,
        "speedup_vs_documented_35s_baseline": round(
            DOCUMENTED_LEGACY_SECONDS / best, 1
        ),
        "documented_speedup_gate_30x": (
            DOCUMENTED_LEGACY_SECONDS / best >= 30.0
        ),
    }

    if include_legacy:
        legacy_n = legacy_events or n_events
        if legacy_n != n_events:
            legacy_events_data = generate_events(legacy_n, min(n_samples, 2000),
                                                 seed=seed + 1)
            cols = legacy_events_data
            samples = list(legacy_events_data.samples)
        else:
            cols = events
            samples = list(events.samples)
        print(f"running legacy baseline on {legacy_n:,} events ...", flush=True)
        t0 = time.perf_counter()
        replay_legacy(cols.codes, cols.oids, cols.prices, cols.qtys, cols.qty2,
                      samples, price_scale=cols.price_scale)
        legacy_s = time.perf_counter() - t0
        ratio = legacy_s / best if best > 0 else float("inf")
        result["legacy_seconds"] = round(legacy_s, 3)
        result["legacy_events"] = legacy_n
        result["speedup_vs_native_measured_legacy"] = round(ratio, 2)
        result["speedup_gate_30x"] = ratio >= 30.0
        print(f"legacy={legacy_s:.2f}s speedup={ratio:.1f}x "
              f"(gate >=30x: {ratio >= 30})", flush=True)

    out_dir = ROOT / "results"
    out_dir.mkdir(exist_ok=True)
    (out_dir / "bench_python.json").write_text(
        json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8"
    )
    print(f"wrote {out_dir / 'bench_python.json'}", flush=True)
    return result


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    include_legacy = "--legacy" in args
    n_events = 10_000_000
    if "--n" in args:
        n_events = int(args[args.index("--n") + 1])
    result = run_benchmark(n_events=n_events, include_legacy=include_legacy)
    ok = (
        result["time_gate_1_1s"]
        and result["memory_gate_350mib"]
        and result["documented_speedup_gate_30x"]
    )
    if include_legacy:
        ok = ok and result.get("speedup_gate_30x", False)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
