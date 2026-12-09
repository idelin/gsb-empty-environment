"""Deterministic synthetic preference batches for the alignment test suite."""

from __future__ import annotations

import torch

from shard_dpo.data import PreferenceBatch


def make_preference_batch(
    *,
    num_pairs: int = 13,
    vocab_size: int = 17,
    prompt_len: int = 4,
    max_response_len: int = 9,
    invalid_rows: tuple[int, ...] = (2, 11),
    seed: int = 20261209,
) -> PreferenceBatch:
    """Build a batch with shared prompts, unequal responses and padding.

    Layout of every row::

        [ prompt tokens ][ response tokens ][ right padding ]
        |-- mask = 0 ---||--- mask = 1 ----||-- mask = 0 --|

    Rows in ``invalid_rows`` get an all-zero mask on at least one side.
    """
    generator = torch.Generator().manual_seed(seed)
    invalid_rows = tuple(r for r in invalid_rows if 0 <= r < num_pairs)

    def build_side(side_seed: int, *, allow_invalid: bool) -> tuple[torch.Tensor, torch.Tensor]:
        side_gen = torch.Generator().manual_seed(side_seed)
        total_len = prompt_len + max_response_len
        ids = torch.randint(0, vocab_size, (num_pairs, total_len), generator=side_gen)
        mask = torch.zeros((num_pairs, total_len), dtype=torch.bool)
        for row in range(num_pairs):
            response_len = int(
                torch.randint(1, max_response_len + 1, (1,), generator=side_gen).item()
            )
            mask[row, prompt_len : prompt_len + response_len] = True
        for row in invalid_rows:
            if allow_invalid:
                mask[row, :] = False
        return ids, mask

    chosen_ids, chosen_mask = build_side(seed, allow_invalid=True)
    rejected_ids, rejected_mask = build_side(seed + 1, allow_invalid=False)
    # Guarantee at least one pair is invalid on the rejected side too.
    if invalid_rows:
        rejected_mask[invalid_rows[0], :] = False
    return PreferenceBatch(
        chosen_ids=chosen_ids,
        chosen_mask=chosen_mask,
        rejected_ids=rejected_ids,
        rejected_mask=rejected_mask,
    )


def uneven_shard_plan(num_pairs: int, num_shards: int, seed: int = 7) -> list[int]:
    """Random composition of ``num_pairs`` into ``num_shards`` non-negative parts."""
    generator = torch.Generator().manual_seed(seed + num_shards)
    cuts = torch.randint(0, num_pairs + 1, (num_shards - 1,), generator=generator).tolist()
    cuts = [0] + sorted(cuts) + [num_pairs]
    return [cuts[i + 1] - cuts[i] for i in range(num_shards)]


def random_permutation(num_pairs: int, seed: int = 99) -> torch.Tensor:
    generator = torch.Generator().manual_seed(seed)
    return torch.randperm(num_pairs, generator=generator)
