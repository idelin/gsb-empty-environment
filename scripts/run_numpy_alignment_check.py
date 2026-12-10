#!/usr/bin/env python3
"""Run the dependency-light NumPy alignment matrix without PyTorch or pytest."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from cross_shard_adaln.numpy_contract import run_numpy_suite


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--steps", type=int, default=10)
    parser.add_argument("--lr", type=float, default=0.05)
    parser.add_argument("--gate-scale", type=float, default=0.0)
    args = parser.parse_args(argv)

    suite = run_numpy_suite(
        quick=args.quick,
        steps=args.steps,
        lr=args.lr,
        gate_scale=args.gate_scale,
    )
    print(f"cases={suite['case_count']} passed={suite['passed']} tolerance={suite['tolerance']}")
    for key, value in suite["worst_errors"].items():
        status = "OK" if value <= suite["tolerance"] else "FAIL"
        print(f"  [{status}] {key}: {value:.12g}")
    if not suite["passed"]:
        for report in suite["reports"]:
            if not report.passed:
                print("failed case:", report.config, report.worst_errors)
    return 0 if suite["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
