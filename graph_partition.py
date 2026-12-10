"""Top-level entry module for the native GSB graph partitioner.

This thin shim makes ``import graph_partition`` work regardless of whether the
workspace is installed as a package or added to ``sys.path`` directly.
"""

import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

from gsb_partition.api import (  # noqa: E402
    GraphPartitioner,
    PartitionLabels,
    PartitionResult,
    check_balance,
    cut_weight,
    partition,
    partition_graph,
    balanced_partition,
    kway_partition,
    fast_partition,
    __version__,
)

__all__ = [
    "partition_graph",
    "partition",
    "balanced_partition",
    "kway_partition",
    "fast_partition",
    "GraphPartitioner",
    "PartitionLabels",
    "PartitionResult",
    "check_balance",
    "cut_weight",
    "__version__",
]


def main(argv=None):  # pragma: no cover - CLI convenience
    import argparse
    import json

    parser = argparse.ArgumentParser(description="Balanced K-way graph partitioner")
    parser.add_argument("graph", help="path to a JSON edge list or adjacency file")
    parser.add_argument("-k", type=int, required=True)
    parser.add_argument("--seed", type=int, default=20261211)
    parser.add_argument("--imbalance", type=float, default=0.03)
    parser.add_argument("--out", default=None)
    args = parser.parse_args(argv)

    with open(args.graph, "r", encoding="utf-8") as handle:
        data = json.load(handle)
    labels = partition_graph(data, k=args.k, seed=args.seed,
                             imbalance=args.imbalance)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as handle:
            json.dump(list(labels), handle)
    print(json.dumps({
        "n": len(labels),
        "k": args.k,
        "cut_weight": labels.cut_weight,
        "part_weights": labels.part_weights,
        "max_deviation": labels.max_deviation,
        "balanced": labels.balanced,
        "seconds": labels.solve_seconds,
    }))
    return 0 if labels.balanced else 2


if __name__ == "__main__":  # pragma: no cover
    raise SystemExit(main())
