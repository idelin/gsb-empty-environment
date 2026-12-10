"""Command line interface: ``python -m cosjoin --input X --output edges.jsonl``."""

from __future__ import annotations

import argparse
import resource
import sys
import time

from .core import join_csr
from .io import load_csr, save_edges


def _peak_rss_mb() -> float:
    usage = resource.getrusage(resource.RUSAGE_SELF)
    value = usage.ru_maxrss
    if sys.platform == "darwin":
        return value / (1024.0 * 1024.0)
    return value / 1024.0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m cosjoin",
        description="Exact native cosine similarity join for sparse vectors.",
    )
    parser.add_argument("--input", "-i", required=True,
                        help="Input file: .npz (CSR arrays), .jsonl, .json, .npy or .csr")
    parser.add_argument("--output", "-o", required=True,
                        help="Output edge file: .jsonl, .csv or .npz")
    parser.add_argument("--threshold", "-t", type=float, default=0.85,
                        help="Cosine threshold in (0, 1] (default: 0.85)")
    parser.add_argument("--quiet", "-q", action="store_true",
                        help="Do not print a summary to stdout")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    started = time.perf_counter()
    csr = load_csr(args.input)
    loaded = time.perf_counter()
    edges = join_csr(csr, args.threshold)
    joined = time.perf_counter()
    save_edges(args.output, edges)
    finished = time.perf_counter()

    if not args.quiet:
        stats = edges.stats
        print(
            f"cosjoin: n={stats.get('n', csr[3])} edges={len(edges)} "
            f"threshold={args.threshold:g}",
            file=sys.stdout,
        )
        print(
            f"cosjoin: load={loaded - started:.3f}s join={stats.get('join_seconds', joined - loaded):.3f}s "
            f"total={finished - started:.3f}s peak_rss={_peak_rss_mb():.1f}MB",
            file=sys.stdout,
        )
        print(f"cosjoin: wrote {args.output}", file=sys.stdout)
    return 0


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())
