"""Measure RSS stages for a 5,000,000-point decimation call."""

from __future__ import annotations

import argparse
import resource
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from benchmarks.benchmark import make_data
import waveform_decimator as wd


def max_rss_bytes() -> int:
    value = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if sys.platform != "darwin":
        value *= 1024
    return value


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", default="smooth")
    parser.add_argument("--n", type=int, default=5_000_000)
    parser.add_argument("--call", action="store_true")
    args = parser.parse_args()

    print(f"after_import max_rss={max_rss_bytes()} bytes")
    timestamps, values, tolerance = make_data(args.mode, args.n)
    input_bytes = timestamps.nbytes + values.nbytes
    print(f"after_data input_bytes={input_bytes} max_rss={max_rss_bytes()} bytes")

    if args.call:
        indices = wd.decimate_indices(
            timestamps, values, tolerance, backend="native")
        print(f"after_call selected={len(indices)} max_rss={max_rss_bytes()} bytes")
        print(f"result_dtype={indices.dtype} base_type={type(indices.base).__name__}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
