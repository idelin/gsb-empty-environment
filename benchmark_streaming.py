import argparse
import math
import random
import time

from streaming_second_order import WeightedCovarianceAccumulator


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Benchmark the streaming second-order module")
    parser.add_argument("--dimension", type=int, default=32)
    parser.add_argument("--samples", type=int, default=1_000_000)
    parser.add_argument("--block-size", type=int, default=10_000)
    parser.add_argument("--weights", action="store_true")
    parser.add_argument("--seed", type=int, default=20261210)
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    rng = random.Random(args.seed)
    accumulator = WeightedCovarianceAccumulator(args.dimension)

    started = time.perf_counter()
    remaining = args.samples
    while remaining > 0:
        block_size = min(args.block_size, remaining)
        rows = []
        weights = []
        for _ in range(block_size):
            rows.append([rng.gauss(0.0, 1.0) * (10.0 ** rng.choice((-3, 0, 3))) for _ in range(args.dimension)])
            if args.weights:
                weights.append(0.25 + rng.random())
        if args.weights:
            accumulator.update(rows, weights)
        else:
            accumulator.update(rows)
        remaining -= block_size
    update_elapsed = time.perf_counter() - started

    export_started = time.perf_counter()
    covariance = accumulator.covariance_matrix()
    correlation = accumulator.correlation_matrix()
    export_elapsed = time.perf_counter() - export_started

    trace = min(
        sum(abs(value) for row in covariance for value in row) / (args.dimension * args.dimension),
        sum(abs(value) for row in correlation for value in row) / (args.dimension * args.dimension),
    )

    throughput = args.samples / update_elapsed
    pair_updates = args.samples * args.dimension * (args.dimension + 1) / 2
    print(f"dimension={args.dimension} samples={args.samples}")
    print(f"update_seconds={update_elapsed:.3f} throughput_rows_per_second={throughput:,.0f}")
    print(f"unique_pair_updates_per_second={pair_updates / update_elapsed:,.0f}")
    print(f"export_seconds={export_elapsed:.3f} mean_first={accumulator.mean_vector()[0]:.12g}")
    print(f"matrix_sanity_abs_mean={trace:.12g} diagonal_correlation={correlation[0][0]:.1f}")
    if not math.isfinite(trace):
        raise SystemExit("benchmark produced non-finite statistics")


if __name__ == "__main__":
    main()
