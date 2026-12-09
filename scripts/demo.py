"""End-to-end demonstration: uneven shards, empty shard, micro-batches.

Run on any CPU host with torch installed::

    python scripts/demo.py
"""

from __future__ import annotations

import sys
from pathlib import Path

import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from shard_dpo import (  # noqa: E402
    Coordinator,
    PolicyLM,
    build_shards,
    freeze_copy,
    run_unsharded_reference,
)
from tests.synthetic import make_preference_batch  # noqa: E402


def main() -> None:
    torch.manual_seed(0)
    batch = make_preference_batch()
    policy = PolicyLM(vocab_size=17, hidden_size=12, seed=0)
    reference = freeze_copy(policy)

    ref = run_unsharded_reference(policy, reference, batch, beta=0.1)

    # 6 uneven shards over 13 pairs, including an explicitly empty shard.
    plan = [3, 0, 4, 2, 1, 3]
    assert sum(plan) == batch.size
    shards = build_shards(batch, plan)
    result = Coordinator(policy, reference, beta=0.1).run(
        shards, microbatch_sizes=[2, 1, 3, 1, 1, 2]
    )

    print(f"unsharded reference loss : {ref.loss:.12f}")
    print(f"sharded coordinator loss : {result.loss:.12f}")
    worst = max(
        float(torch.linalg.norm(result.gradients[name] - grad) / torch.linalg.norm(grad))
        for name, grad in ref.gradients.items()
    )
    print(f"worst gradient rel-error  : {worst:.3e}")
    for shard_index, outputs in enumerate(result.worker_outputs):
        tokens = shards[shard_index].num_valid_tokens()
        peak = max((item.peak_logit_rows for item in outputs), default=0)
        print(f"shard {shard_index}: pairs={plan[shard_index]:2d} valid_tokens={tokens:3d} peak_rows={peak:3d}")


if __name__ == "__main__":
    main()
