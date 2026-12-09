#!/usr/bin/env python3
"""Target-scale benchmark for the seqclosed Python host module."""

from __future__ import annotations

import argparse
import array
import resource
import statistics
import sys
import time
from pathlib import Path
import random

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from seqclosed import mine_closed_sequences, mine_flat_sequences


def make_sequences(args: argparse.Namespace):
    rng = random.Random(0x5EED20261210)
    sequence_count = args.sequences
    long_count = min(args.long_sequences, sequence_count)
    long_length = args.long_length
    long_events = long_count * long_length
    short_count = sequence_count - long_count
    short_events = max(0, args.events - long_events)
    short_average = short_events / max(1, short_count)
    block = (0, 0, 0, 0, 0, 0, 0, 1, 2, 3)

    sequences = []
    flat_events = array.array("I")
    offsets = array.array("Q", [0])

    for sequence_index in range(sequence_count):
        if sequence_index < long_count:
            if args.mode == "repeat":
                events = [block[i % len(block)] for i in range(long_length)]
            elif args.mode == "skew":
                events = []
                for _ in range(long_length):
                    roll = rng.randrange(100)
                    if roll < 45:
                        events.append(0)
                    elif roll < 75:
                        events.append(1 + rng.randrange(9))
                    else:
                        events.append(10 + rng.randrange(49_990))
            else:
                events = [rng.randrange(50_000) for _ in range(long_length)]
        else:
            length = int(short_average)
            if rng.randrange(100) < 35:
                length += rng.randrange(4)
            if rng.randrange(100) < 20 and length > 1:
                length -= 1
            events = []
            for _ in range(max(0, length)):
                roll = rng.randrange(100)
                if roll < 30:
                    events.append(0)
                elif roll < 65:
                    events.append(1 + rng.randrange(20))
                else:
                    events.append(1 + rng.randrange(49_999))

        if args.format == "list":
            sequences.append(events)
        elif args.format == "array":
            sequences.append(array.array("I", events))
        else:
            flat_events.extend(events)
            offsets.append(len(flat_events))

    if args.format == "flat":
        return None, flat_events, offsets
    return sequences, None, None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--sequences", type=int, default=1_000_000)
    parser.add_argument("--events", type=int, default=12_000_000)
    parser.add_argument("--long-sequences", type=int, default=20_000)
    parser.add_argument("--long-length", type=int, default=500)
    parser.add_argument("--mode", choices=("repeat", "skew", "random"),
                        default="repeat")
    parser.add_argument("--format", choices=("list", "array", "flat"),
                        default="array")
    parser.add_argument("--min-support", type=int, default=10_000)
    parser.add_argument("--max-length", type=int, default=3)
    parser.add_argument("--max-gap", type=int, default=3)
    parser.add_argument("--gap-mode", choices=("skipped", "distance"),
                        default="skipped")
    parser.add_argument("--runs", type=int, default=1)
    args = parser.parse_args()

    print("generating benchmark data...", file=sys.stderr)
    sequences, flat_events, offsets = make_sequences(args)

    timings = []
    pattern_count = 0
    for run_index in range(args.runs):
        start = time.perf_counter()
        if args.format == "flat":
            records = mine_flat_sequences(
                flat_events,
                offsets,
                min_support=args.min_support,
                max_length=args.max_length,
                max_gap=args.max_gap,
                gap_mode=args.gap_mode,
            )
        else:
            records = mine_closed_sequences(
                sequences,
                min_support=args.min_support,
                max_length=args.max_length,
                max_gap=args.max_gap,
                gap_mode=args.gap_mode,
            )
        elapsed_ms = (time.perf_counter() - start) * 1000.0
        timings.append(elapsed_ms)
        pattern_count = len(records)
        print(f"run={run_index} elapsed_ms={elapsed_ms:.3f} patterns={pattern_count}",
              file=sys.stderr)

    rss_bytes = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
    if sys.platform == "darwin":
        peak_mb = rss_bytes / 1024.0 / 1024.0
    else:
        peak_mb = rss_bytes / 1024.0

    print(
        "result "
        f"min_ms={min(timings):.3f} "
        f"median_ms={statistics.median(timings):.3f} "
        f"patterns={pattern_count} peak_rss_mb={peak_mb:.1f} "
        f"format={args.format} mode={args.mode}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
