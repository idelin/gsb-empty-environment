"""Memory-bounded, shard-invariant metric mining and triplet losses.

The main public objects are :class:`CrossShardTripletLoss`,
:class:`CrossShardHardNegativeMiner`,
:class:`CrossShardSemiHardNegativeMiner`, and the functional wrapper
:func:`cross_shard_triplet_loss`.

Mining never allocates the complete ``N x N`` pairwise distance matrix.  Every
distance evaluation is performed in row/column blocks whose size is controlled
by :class:`ChunkQuota`.  Ties are resolved by the smallest global row index,
which makes the selected pairs identical to a first-occurrence
``argmax``/``argmin`` oracle on a global matrix regardless of shard count or
uneven shard boundaries.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Any, Sequence

import torch
import torch.nn as nn
import torch.nn.functional as F
from torch import Tensor

__all__ = [
    "ChunkQuota",
    "MiningResult",
    "ChunkedGlobalMiner",
    "CrossShardHardNegativeMiner",
    "CrossShardSemiHardNegativeMiner",
    "CrossShardTripletLoss",
    "CrossShardHardTripletLoss",
    "CrossShardSemiHardTripletLoss",
    "CrossShardMetricLoss",
    "HardNegativeMiner",
    "SemiHardNegativeMiner",
    "CrossShardTripletMarginLoss",
    "HardNegativeTripletLoss",
    "SemiHardNegativeTripletLoss",
    "cross_shard_triplet_loss",
    "mine_cross_shard_triplets",
    "global_reference_triplet_loss",
    "naive_global_triplet_loss",
    "MicroBatchAccumulator",
    "stable_pairwise_distance",
]

_VALID_METRICS = ("euclidean", "cosine")
_HARD_MODES = ("hard", "hard_negative", "batch_hard", "hardest")
_SEMI_MODES = ("semi", "semi_hard", "semihard", "semihard_negative")
_BOTH_MODES = ("both", "hard_and_semi", "hard_semi", "hard+semihard")


@dataclass(frozen=True)
class ChunkQuota:
    """Quota for the largest distance block.

    ``max_elements`` limits the number of scalar distance entries in one
    block.  ``max_rows`` limits the anchor-block height.  If
    ``memory_limit_bytes`` is set, it is interpreted using the distance
    tensor's element size at planning time.
    """

    max_elements: int = 1 << 20
    max_rows: int = 1024
    memory_limit_bytes: int | None = None

    def __post_init__(self) -> None:
        if self.max_elements < 1:
            raise ValueError("max_elements must be positive")
        if self.max_rows < 1:
            raise ValueError("max_rows must be positive")
        if self.memory_limit_bytes is not None and self.memory_limit_bytes < 0:
            raise ValueError("memory_limit_bytes must be non-negative")

    @classmethod
    def for_chunk_size(cls, chunk_size: int) -> "ChunkQuota":
        if chunk_size < 1:
            raise ValueError("chunk_size must be positive")
        return cls(max_elements=chunk_size * chunk_size, max_rows=chunk_size)

    def budget_elements(self, element_size: int = 4) -> int:
        budget = int(self.max_elements)
        if self.memory_limit_bytes is not None:
            budget = min(
                budget,
                max(1, int(self.memory_limit_bytes) // max(1, int(element_size))),
            )
        return max(1, budget)

    def plan(self, n_rows: int, n_cols: int, element_size: int = 4) -> tuple[int, int]:
        """Return ``(block_rows, block_cols)`` satisfying the quota."""
        budget = self.budget_elements(element_size)
        rows = max(1, min(int(n_rows), int(self.max_rows), budget))
        cols = max(1, min(int(n_cols), budget // rows))
        return rows, cols


@dataclass
class MiningResult:
    """Canonical global triplet indices and mining diagnostics."""

    anchor_indices: Tensor
    positive_indices: Tensor
    negative_indices: Tensor
    mode: str
    anchor_count: int
    triplet_count: int
    block_count: int = 0
    peak_block_elements: int = 0
    hard_anchor_indices: Tensor | None = None
    hard_positive_indices: Tensor | None = None
    hard_negative_indices: Tensor | None = None
    semi_anchor_indices: Tensor | None = None
    semi_positive_indices: Tensor | None = None
    semi_negative_indices: Tensor | None = None
    triplet_kind: Tensor | None = None
    stats: dict[str, int | float] = field(default_factory=dict)

    def to(self, device: torch.device | str) -> "MiningResult":
        def move(value: Tensor | None) -> Tensor | None:
            return None if value is None else value.to(device)

        return MiningResult(
            anchor_indices=self.anchor_indices.to(device),
            positive_indices=self.positive_indices.to(device),
            negative_indices=self.negative_indices.to(device),
            mode=self.mode,
            anchor_count=self.anchor_count,
            triplet_count=self.triplet_count,
            block_count=self.block_count,
            peak_block_elements=self.peak_block_elements,
            hard_anchor_indices=move(self.hard_anchor_indices),
            hard_positive_indices=move(self.hard_positive_indices),
            hard_negative_indices=move(self.hard_negative_indices),
            semi_anchor_indices=move(self.semi_anchor_indices),
            semi_positive_indices=move(self.semi_positive_indices),
            semi_negative_indices=move(self.semi_negative_indices),
            triplet_kind=move(self.triplet_kind),
            stats=dict(self.stats),
        )


def _as_label_tensor(labels: Sequence[Tensor] | Tensor) -> Tensor:
    if isinstance(labels, Tensor):
        return labels.long().reshape(-1)
    parts = [torch.as_tensor(item).long().reshape(-1) for item in labels]
    if not parts:
        raise ValueError("at least one label shard is required")
    return torch.cat(parts, dim=0)


def _canonicalize_global_order(
    embeddings: Tensor,
    labels: Tensor,
    global_indices: Sequence[Tensor] | Tensor | None,
) -> tuple[Tensor, Tensor]:
    """Reorder rows by caller-provided stable global sample identifiers."""
    if global_indices is None:
        return embeddings, labels
    if isinstance(global_indices, Tensor):
        global_ids = global_indices.long().reshape(-1)
    else:
        global_ids = torch.cat(
            [torch.as_tensor(item).long().reshape(-1) for item in global_indices],
            dim=0,
        )
    global_ids = global_ids.to(embeddings.device)
    if global_ids.numel() != embeddings.shape[0]:
        raise ValueError("global_indices length does not match the batch size")
    canonical_order = torch.argsort(global_ids, stable=True)
    return embeddings[canonical_order], labels[canonical_order]


def _prepare_shards(
    shard_embeddings: Sequence[Tensor] | Tensor,
    shard_labels: Sequence[Tensor] | Tensor | None,
    shard_sizes: Sequence[int] | None = None,
    global_indices: Sequence[Tensor] | Tensor | None = None,
) -> tuple[Tensor, Tensor, list[Tensor], list[Tensor]]:
    """Validate shards and return concatenated embeddings/labels."""
    if isinstance(shard_embeddings, Tensor):
        embeddings = shard_embeddings
        if embeddings.ndim != 2:
            raise ValueError(f"embeddings must be rank 2, got shape {tuple(embeddings.shape)}")
        if shard_labels is None:
            raise ValueError("labels are required when embeddings is a Tensor")
        labels = _as_label_tensor(shard_labels)
        if labels.numel() != embeddings.shape[0]:
            raise ValueError(
                f"embeddings/labels length mismatch: {embeddings.shape[0]} != {labels.numel()}"
            )
        if shard_sizes is None:
            embedding_shards = [embeddings]
            label_shards = [labels]
        else:
            sizes = [int(size) for size in shard_sizes]
            if sum(sizes) != embeddings.shape[0]:
                raise ValueError(
                    f"shard_sizes sum {sum(sizes)} != batch size {embeddings.shape[0]}"
                )
            embedding_shards = list(torch.split(embeddings, sizes, dim=0))
            label_shards = list(torch.split(labels, sizes, dim=0))
        global_embeddings = embeddings
        labels = labels.to(embeddings.device)
        global_embeddings, labels = _canonicalize_global_order(
            global_embeddings, labels, global_indices
        )
        return global_embeddings, labels, embedding_shards, label_shards

    embedding_shards = list(shard_embeddings)
    if not embedding_shards:
        raise ValueError("at least one embedding shard is required")
    for index, shard in enumerate(embedding_shards):
        if not isinstance(shard, Tensor):
            raise TypeError(f"embedding shard {index} is not a torch.Tensor")
        if shard.ndim != 2:
            raise ValueError(
                f"embedding shard {index} must be rank 2, got {tuple(shard.shape)}"
            )

    if shard_labels is None:
        raise ValueError("shard_labels are required for a sequence of embedding shards")
    if isinstance(shard_labels, Tensor):
        labels = _as_label_tensor(shard_labels)
        expected = sum(shard.shape[0] for shard in embedding_shards)
        if labels.numel() != expected:
            raise ValueError(f"concatenated labels length {labels.numel()} != {expected}")
        label_shards = list(
            torch.split(labels, [shard.shape[0] for shard in embedding_shards], dim=0)
        )
    else:
        label_shards = [torch.as_tensor(item).long().reshape(-1) for item in shard_labels]
        if len(label_shards) != len(embedding_shards):
            raise ValueError("number of embedding and label shards differs")
        labels = torch.cat(label_shards, dim=0)
        for index, (embedding_shard, label_shard) in enumerate(
            zip(embedding_shards, label_shards)
        ):
            if label_shard.numel() != embedding_shard.shape[0]:
                raise ValueError(f"shard {index} embedding/label length mismatch")

    if any(shard.dtype != embedding_shards[0].dtype for shard in embedding_shards):
        raise ValueError("all embedding shards must share dtype")
    if any(shard.device != embedding_shards[0].device for shard in embedding_shards):
        raise ValueError("all embedding shards must share device")
    global_embeddings = torch.cat(embedding_shards, dim=0)
    device = embedding_shards[0].device
    labels = labels.to(device)
    global_embeddings, labels = _canonicalize_global_order(
        global_embeddings, labels, global_indices
    )
    return global_embeddings, labels, embedding_shards, label_shards


def stable_pairwise_distance(
    x: Tensor,
    y: Tensor,
    metric: str = "euclidean",
    eps: float = 1e-12,
    cosine_eps: float = 1e-8,
) -> Tensor:
    """Finite differentiable distance for aligned selected rows.

    Euclidean distance uses ``sqrt(sum((x-y)^2) + eps)``.  The small square
    term gives a zero derivative at exact coincidence instead of the NaN
    produced by ``0 / 0`` in an unregularized norm backward graph.
    """
    metric = metric.lower()
    if metric == "euclidean":
        if eps < 0:
            raise ValueError("eps must be non-negative")
        delta = x - y
        squared = (delta * delta).sum(dim=-1)
        epsilon = torch.as_tensor(float(eps), dtype=squared.dtype, device=squared.device)
        return torch.sqrt(squared + epsilon)
    if metric == "cosine":
        if cosine_eps <= 0:
            raise ValueError("cosine_eps must be positive")
        cosine = F.cosine_similarity(x, y, dim=-1, eps=float(cosine_eps))
        return 1.0 - cosine
    raise ValueError(f"unknown metric {metric!r}; expected one of {_VALID_METRICS}")


class ChunkedGlobalMiner:
    """Deterministic global hard/semi-hard miner using bounded blocks."""

    def __init__(
        self,
        metric: str = "euclidean",
        chunk_size: int = 1024,
        max_block_elements: int | None = None,
        memory_limit_bytes: int | None = None,
        distance_eps: float = 1e-12,
        cosine_eps: float = 1e-8,
        quota: ChunkQuota | None = None,
    ) -> None:
        metric = metric.lower()
        if metric not in _VALID_METRICS:
            raise ValueError(f"unknown metric {metric!r}; expected {_VALID_METRICS}")
        self.metric = metric
        self.distance_eps = float(distance_eps)
        self.cosine_eps = float(cosine_eps)
        if quota is not None:
            self.quota = quota
        elif max_block_elements is not None or memory_limit_bytes is not None:
            self.quota = ChunkQuota(
                max_elements=max_block_elements or chunk_size * chunk_size,
                max_rows=chunk_size,
                memory_limit_bytes=memory_limit_bytes,
            )
        else:
            self.quota = ChunkQuota.for_chunk_size(chunk_size)
        self.block_count = 0
        self.peak_block_elements = 0
        self.peak_block_bytes = 0

    def reset_stats(self) -> None:
        self.block_count = 0
        self.peak_block_elements = 0
        self.peak_block_bytes = 0

    def _block_distance(self, anchor: Tensor, candidate: Tensor) -> Tensor:
        if self.metric == "euclidean":
            return torch.cdist(anchor, candidate, p=2.0)
        anchor_normalized = F.normalize(
            anchor, dim=1, p=2.0, eps=float(self.cosine_eps)
        )
        candidate_normalized = F.normalize(
            candidate, dim=1, p=2.0, eps=float(self.cosine_eps)
        )
        return 1.0 - torch.mm(anchor_normalized, candidate_normalized.t())

    def _plan_block(self, n_rows: int, n_cols: int, dtype: torch.dtype) -> tuple[int, int]:
        element_size = torch.empty((), dtype=dtype).element_size()
        rows, cols = self.quota.plan(n_rows, n_cols, element_size)
        elements = rows * cols
        self.block_count += 1
        self.peak_block_elements = max(self.peak_block_elements, elements)
        self.peak_block_bytes = max(
            self.peak_block_bytes, elements * int(element_size)
        )
        return rows, cols

    @staticmethod
    def _block_first_extreme(
        distances: Tensor, valid: Tensor, maximize: bool
    ) -> tuple[Tensor, Tensor]:
        if maximize:
            masked = distances.masked_fill(~valid, float("-inf"))
            return masked.max(dim=1)
        masked = distances.masked_fill(~valid, float("inf"))
        return masked.min(dim=1)

    def _hardest_positives(
        self, embeddings: Tensor, labels: Tensor
    ) -> tuple[Tensor, Tensor]:
        n_samples = embeddings.shape[0]
        device = embeddings.device
        dtype = embeddings.dtype
        best_distance = torch.full(
            (n_samples,), float("-inf"), dtype=dtype, device=device
        )
        best_index = torch.full((n_samples,), -1, dtype=torch.long, device=device)
        budget = self.quota.budget_elements(
            torch.empty((), dtype=dtype).element_size()
        )

        # Stable sorting preserves global input order inside each label group,
        # so group member indices are already in canonical tie-break order.
        ordered = torch.argsort(labels, stable=True)
        ordered_labels = labels[ordered]
        group_sizes = torch.unique_consecutive(
            ordered_labels, return_counts=True
        )[1].tolist()

        group_start = 0
        for group_size_value in group_sizes:
            group_size = int(group_size_value)
            group = ordered[group_start : group_start + group_size]
            group_start += group_size
            if group_size < 2:
                continue

            anchor_offset = 0
            while anchor_offset < group_size:
                anchor_count = max(
                    1,
                    min(
                        self.quota.max_rows,
                        group_size - anchor_offset,
                        budget,
                    ),
                )
                anchor_local = torch.arange(
                    anchor_offset, anchor_offset + anchor_count, device=device
                )
                anchor_global = group[anchor_local]
                anchor_embeddings = embeddings[anchor_global]

                candidate_offset = 0
                while candidate_offset < group_size:
                    _, candidate_width = self._plan_block(
                        anchor_count, group_size - candidate_offset, dtype
                    )
                    candidate_local = torch.arange(
                        candidate_offset,
                        candidate_offset + candidate_width,
                        device=device,
                    )
                    candidate_global = group[candidate_local]
                    block = self._block_distance(
                        anchor_embeddings, embeddings[candidate_global]
                    )
                    valid = anchor_global[:, None] != candidate_global[None, :]
                    block_best_distance, block_local = self._block_first_extreme(
                        block, valid, maximize=True
                    )
                    block_best_index = candidate_global[block_local]
                    current_distance = best_distance[anchor_global]
                    improved = block_best_distance > current_distance
                    best_distance[anchor_global] = torch.where(
                        improved, block_best_distance, current_distance
                    )
                    best_index[anchor_global] = torch.where(
                        improved, block_best_index, best_index[anchor_global]
                    )
                    candidate_offset += candidate_width
                anchor_offset += anchor_count

        return best_distance, best_index

    def _global_negatives(
        self,
        embeddings: Tensor,
        labels: Tensor,
        positive_distance: Tensor,
        positive_index: Tensor,
        margin: float,
        semi_margin: float | None,
        compute_semi: bool = True,
    ) -> tuple[Tensor, Tensor, Tensor, Tensor]:
        n_samples = embeddings.shape[0]
        device = embeddings.device
        dtype = embeddings.dtype
        eligible_anchors = torch.nonzero(
            positive_index >= 0, as_tuple=False
        ).reshape(-1)
        invalid_index = torch.full((n_samples,), -1, dtype=torch.long, device=device)
        infinite_distance = torch.full(
            (n_samples,), float("inf"), dtype=dtype, device=device
        )
        if eligible_anchors.numel() == 0:
            return (
                infinite_distance.clone(),
                invalid_index.clone(),
                infinite_distance.clone(),
                invalid_index.clone(),
            )

        best_hard_distance = infinite_distance.clone()
        best_hard_index = invalid_index.clone()
        if compute_semi:
            best_semi_distance = infinite_distance.clone()
            best_semi_index = invalid_index.clone()
        else:
            best_semi_distance = infinite_distance
            best_semi_index = invalid_index
        budget = self.quota.budget_elements(
            torch.empty((), dtype=dtype).element_size()
        )
        if compute_semi:
            semi_upper_offset = float(margin if semi_margin is None else semi_margin)
            semi_upper = torch.as_tensor(
                semi_upper_offset, dtype=dtype, device=device
            )

        anchor_offset = 0
        while anchor_offset < eligible_anchors.numel():
            anchor_count = max(
                1,
                min(
                    self.quota.max_rows,
                    eligible_anchors.numel() - anchor_offset,
                    budget,
                ),
            )
            anchor_global = eligible_anchors[
                anchor_offset : anchor_offset + anchor_count
            ]
            anchor_embeddings = embeddings[anchor_global]
            anchor_labels = labels[anchor_global]
            anchor_positive_distance = positive_distance[anchor_global]

            candidate_start = 0
            while candidate_start < n_samples:
                _, candidate_width = self._plan_block(
                    anchor_count, n_samples - candidate_start, dtype
                )
                candidate_global = torch.arange(
                    candidate_start, candidate_start + candidate_width, device=device
                )
                block = self._block_distance(
                    anchor_embeddings, embeddings[candidate_global]
                )
                negative_mask = (
                    labels[candidate_global][None, :] != anchor_labels[:, None]
                )

                hard_values, hard_local = self._block_first_extreme(
                    block, negative_mask, maximize=False
                )
                hard_block_index = candidate_global[hard_local]
                current_hard_distance = best_hard_distance[anchor_global]
                hard_improved = hard_values < current_hard_distance
                best_hard_distance[anchor_global] = torch.where(
                    hard_improved, hard_values, current_hard_distance
                )
                best_hard_index[anchor_global] = torch.where(
                    hard_improved,
                    hard_block_index,
                    best_hard_index[anchor_global],
                )

                if compute_semi:
                    lower_bound = block > anchor_positive_distance[:, None]
                    upper_bound = block < (
                        anchor_positive_distance[:, None] + semi_upper
                    )
                    semi_mask = negative_mask & lower_bound & upper_bound
                    semi_values, semi_local = self._block_first_extreme(
                        block, semi_mask, maximize=False
                    )
                    semi_block_index = candidate_global[semi_local]
                    current_semi_distance = best_semi_distance[anchor_global]
                    semi_improved = semi_values < current_semi_distance
                    best_semi_distance[anchor_global] = torch.where(
                        semi_improved, semi_values, current_semi_distance
                    )
                    best_semi_index[anchor_global] = torch.where(
                        semi_improved,
                        semi_block_index,
                        best_semi_index[anchor_global],
                    )

                candidate_start += candidate_width
            anchor_offset += anchor_count

        return (
            best_hard_distance,
            best_hard_index,
            best_semi_distance,
            best_semi_index,
        )

    @staticmethod
    def _normalize_mode(mode: str) -> str:
        normalized = mode.lower()
        if normalized in _HARD_MODES:
            return "hard"
        if normalized in _SEMI_MODES:
            return "semi"
        if normalized in _BOTH_MODES:
            return "both"
        raise ValueError(
            f"unknown mining mode {mode!r}; use 'hard', 'semi', or 'both'"
        )

    def mine(
        self,
        embeddings: Tensor,
        labels: Tensor,
        mode: str = "hard",
        margin: float = 1.0,
        semi_margin: float | None = None,
        semi_fallback: str = "hard",
    ) -> MiningResult:
        """Return canonical global triplet indices.

        ``mode='hard'`` uses the farthest same-label sample and nearest
        different-label sample for every anchor with both candidates.

        ``mode='semi'`` chooses the nearest negative satisfying
        ``d_positive < d_negative < d_positive + semi_margin``.  With
        ``semi_fallback='hard'`` (default), anchors without such a negative
        use their global hardest negative; ``'skip'`` omits them.

        ``mode='both'`` emits one hard and one semi triplet per available
        anchor/candidate.
        """
        mode_kind = self._normalize_mode(mode)
        if semi_fallback not in ("hard", "skip"):
            raise ValueError("semi_fallback must be 'hard' or 'skip'")
        if embeddings.ndim != 2:
            raise ValueError("embeddings must be rank 2")
        labels = labels.long().reshape(-1)
        if labels.numel() != embeddings.shape[0]:
            raise ValueError("embeddings/labels length mismatch")

        self.reset_stats()
        with torch.no_grad():
            detached = embeddings.detach()
            positive_distance, positive_index = self._hardest_positives(
                detached, labels
            )
            (
                hard_negative_distance,
                hard_negative_index,
                semi_negative_distance,
                semi_negative_index,
            ) = self._global_negatives(
                detached,
                labels,
                positive_distance,
                positive_index,
                margin=margin,
                semi_margin=semi_margin,
                compute_semi=mode_kind != "hard",
            )

            hard_valid = (positive_index >= 0) & (hard_negative_index >= 0)
            semi_valid = (positive_index >= 0) & (semi_negative_index >= 0)

            hard_anchors = torch.nonzero(hard_valid, as_tuple=False).reshape(-1)
            hard_result = (
                hard_anchors,
                positive_index[hard_anchors],
                hard_negative_index[hard_anchors],
            )
            semi_anchors = torch.nonzero(semi_valid, as_tuple=False).reshape(-1)
            semi_result = (
                semi_anchors,
                positive_index[semi_anchors],
                semi_negative_index[semi_anchors],
            )

            if mode_kind == "hard":
                anchor_indices = hard_result[0]
                positive_indices = hard_result[1]
                negative_indices = hard_result[2]
                triplet_kind = torch.zeros(
                    anchor_indices.numel(), dtype=torch.long, device=embeddings.device
                )
            elif mode_kind == "semi" and semi_fallback == "skip":
                anchor_indices = semi_result[0]
                positive_indices = semi_result[1]
                negative_indices = semi_result[2]
                triplet_kind = torch.zeros(
                    anchor_indices.numel(), dtype=torch.long, device=embeddings.device
                )
            elif mode_kind == "semi":
                selected_negative = torch.where(
                    semi_valid, semi_negative_index, hard_negative_index
                )
                anchor_indices = hard_result[0]
                positive_indices = positive_index[anchor_indices]
                negative_indices = selected_negative[anchor_indices]
                triplet_kind = torch.zeros(
                    anchor_indices.numel(), dtype=torch.long, device=embeddings.device
                )
            else:
                anchor_indices = torch.cat(
                    [hard_result[0], semi_result[0]], dim=0
                )
                positive_indices = torch.cat(
                    [hard_result[1], semi_result[1]], dim=0
                )
                negative_indices = torch.cat(
                    [hard_result[2], semi_result[2]], dim=0
                )
                triplet_kind = torch.cat(
                    [
                        torch.zeros(
                            hard_result[0].numel(),
                            dtype=torch.long,
                            device=embeddings.device,
                        ),
                        torch.ones(
                            semi_result[0].numel(),
                            dtype=torch.long,
                            device=embeddings.device,
                        ),
                    ],
                    dim=0,
                )

        stats: dict[str, int | float] = {
            "n_samples": int(embeddings.shape[0]),
            "n_dim": int(embeddings.shape[1]),
            "n_labels": int(torch.unique(labels).numel()),
            "hard_anchors": int(hard_result[0].numel()),
            "semi_anchors": int(semi_result[0].numel()),
            "block_calls": int(self.block_count),
            "peak_block_elements": int(self.peak_block_elements),
            "peak_block_bytes": int(self.peak_block_bytes),
        }
        return MiningResult(
            anchor_indices=anchor_indices,
            positive_indices=positive_indices,
            negative_indices=negative_indices,
            mode=mode_kind,
            anchor_count=int((positive_index >= 0).sum()),
            triplet_count=int(anchor_indices.numel()),
            block_count=int(self.block_count),
            peak_block_elements=int(self.peak_block_elements),
            hard_anchor_indices=hard_result[0],
            hard_positive_indices=hard_result[1],
            hard_negative_indices=hard_result[2],
            semi_anchor_indices=semi_result[0],
            semi_positive_indices=semi_result[1],
            semi_negative_indices=semi_result[2],
            triplet_kind=triplet_kind,
            stats=stats,
        )


class CrossShardHardNegativeMiner(ChunkedGlobalMiner):
    """Named HardNegative mining entry point."""

    def mine_hard(
        self, embeddings: Tensor, labels: Tensor, margin: float = 1.0
    ) -> MiningResult:
        return self.mine(embeddings, labels, mode="hard", margin=margin)


class CrossShardSemiHardNegativeMiner(ChunkedGlobalMiner):
    """Named SemiHard mining entry point."""

    def mine_semi(
        self,
        embeddings: Tensor,
        labels: Tensor,
        margin: float = 1.0,
        semi_margin: float | None = None,
        fallback: str = "hard",
    ) -> MiningResult:
        return self.mine(
            embeddings,
            labels,
            mode="semi",
            margin=margin,
            semi_margin=semi_margin,
            semi_fallback=fallback,
        )


class CrossShardTripletLoss(nn.Module):
    """Cross-shard global mining followed by stable TripletMargin loss."""

    def __init__(
        self,
        margin: float = 1.0,
        metric: str = "euclidean",
        mining: str = "hard",
        reduction: str = "mean",
        chunk_size: int = 1024,
        max_block_elements: int | None = None,
        memory_limit_bytes: int | None = None,
        distance_eps: float = 1e-12,
        cosine_eps: float = 1e-8,
        semi_margin: float | None = None,
        semi_fallback: str = "hard",
        loss_weight: float = 1.0,
    ) -> None:
        super().__init__()
        if margin < 0:
            raise ValueError("margin must be non-negative")
        if reduction not in ("mean", "sum", "none"):
            raise ValueError("reduction must be 'mean', 'sum', or 'none'")
        self.margin = float(margin)
        self.metric = metric.lower()
        self.mining = mining.lower()
        self.reduction = reduction
        self.semi_margin = None if semi_margin is None else float(semi_margin)
        self.semi_fallback = semi_fallback
        self.loss_weight = float(loss_weight)
        self.distance_eps = float(distance_eps)
        self.cosine_eps = float(cosine_eps)
        self.miner = ChunkedGlobalMiner(
            metric=self.metric,
            chunk_size=chunk_size,
            max_block_elements=max_block_elements,
            memory_limit_bytes=memory_limit_bytes,
            distance_eps=self.distance_eps,
            cosine_eps=self.cosine_eps,
        )
        self.last_result: MiningResult | None = None

    def forward(
        self,
        shard_embeddings: Sequence[Tensor] | Tensor,
        shard_labels: Sequence[Tensor] | Tensor | None = None,
        shard_sizes: Sequence[int] | None = None,
        *,
        global_indices: Sequence[Tensor] | Tensor | None = None,
        scale: float | None = None,
        return_mining: bool = False,
    ) -> Tensor | tuple[Tensor, MiningResult]:
        global_embeddings, labels, _, _ = _prepare_shards(
            shard_embeddings, shard_labels, shard_sizes, global_indices
        )
        result = self.miner.mine(
            global_embeddings,
            labels,
            mode=self.mining,
            margin=self.margin,
            semi_margin=self.semi_margin,
            semi_fallback=self.semi_fallback,
        )
        self.last_result = result

        if result.triplet_count == 0:
            if self.reduction == "none":
                loss = global_embeddings.new_zeros((0,))
            else:
                loss = global_embeddings.sum() * 0.0
        else:
            anchor_embeddings = global_embeddings[result.anchor_indices]
            positive_embeddings = global_embeddings[result.positive_indices]
            negative_embeddings = global_embeddings[result.negative_indices]
            d_positive = stable_pairwise_distance(
                anchor_embeddings,
                positive_embeddings,
                metric=self.metric,
                eps=self.distance_eps,
                cosine_eps=self.cosine_eps,
            )
            d_negative = stable_pairwise_distance(
                anchor_embeddings,
                negative_embeddings,
                metric=self.metric,
                eps=self.distance_eps,
                cosine_eps=self.cosine_eps,
            )
            per_triplet = F.relu(
                d_positive - d_negative + torch.as_tensor(
                    self.margin, dtype=d_positive.dtype, device=d_positive.device
                )
            )
            if self.reduction == "mean":
                loss = per_triplet.mean()
            elif self.reduction == "sum":
                loss = per_triplet.sum()
            else:
                loss = per_triplet

        if self.loss_weight != 1.0:
            loss = loss * self.loss_weight
        if scale is not None:
            loss = loss * float(scale)

        if return_mining:
            return loss, result
        return loss

    def mine(
        self,
        shard_embeddings: Sequence[Tensor] | Tensor,
        shard_labels: Sequence[Tensor] | Tensor | None = None,
        shard_sizes: Sequence[int] | None = None,
        global_indices: Sequence[Tensor] | Tensor | None = None,
    ) -> MiningResult:
        global_embeddings, labels, _, _ = _prepare_shards(
            shard_embeddings, shard_labels, shard_sizes, global_indices
        )
        return self.miner.mine(
            global_embeddings,
            labels,
            mode=self.mining,
            margin=self.margin,
            semi_margin=self.semi_margin,
            semi_fallback=self.semi_fallback,
        )


class CrossShardHardTripletLoss(CrossShardTripletLoss):
    def __init__(self, *args: Any, **kwargs: Any) -> None:
        kwargs.setdefault("mining", "hard")
        super().__init__(*args, **kwargs)


class CrossShardSemiHardTripletLoss(CrossShardTripletLoss):
    def __init__(self, *args: Any, **kwargs: Any) -> None:
        kwargs.setdefault("mining", "semi")
        kwargs.setdefault("semi_fallback", "hard")
        super().__init__(*args, **kwargs)


CrossShardMetricLoss = CrossShardTripletLoss
CrossShardTripletMarginLoss = CrossShardTripletLoss
HardNegativeTripletLoss = CrossShardHardTripletLoss
SemiHardNegativeTripletLoss = CrossShardSemiHardTripletLoss
HardNegativeMiner = CrossShardHardNegativeMiner
SemiHardNegativeMiner = CrossShardSemiHardNegativeMiner


def cross_shard_triplet_loss(
    shard_embeddings: Sequence[Tensor] | Tensor,
    shard_labels: Sequence[Tensor] | Tensor | None = None,
    *,
    margin: float = 1.0,
    metric: str = "euclidean",
    mining: str = "hard",
    reduction: str = "mean",
    chunk_size: int = 1024,
    max_block_elements: int | None = None,
    memory_limit_bytes: int | None = None,
    distance_eps: float = 1e-12,
    cosine_eps: float = 1e-8,
    semi_margin: float | None = None,
    semi_fallback: str = "hard",
    global_indices: Sequence[Tensor] | Tensor | None = None,
    scale: float | None = None,
) -> Tensor:
    """Functional wrapper for :class:`CrossShardTripletLoss`."""
    loss_module = CrossShardTripletLoss(
        margin=margin,
        metric=metric,
        mining=mining,
        reduction=reduction,
        chunk_size=chunk_size,
        max_block_elements=max_block_elements,
        memory_limit_bytes=memory_limit_bytes,
        distance_eps=distance_eps,
        cosine_eps=cosine_eps,
        semi_margin=semi_margin,
        semi_fallback=semi_fallback,
    )
    return loss_module(
        shard_embeddings,
        shard_labels,
        global_indices=global_indices,
        scale=scale,
    )


def mine_cross_shard_triplets(
    shard_embeddings: Sequence[Tensor] | Tensor,
    shard_labels: Sequence[Tensor] | Tensor | None = None,
    *,
    mode: str = "hard",
    margin: float = 1.0,
    metric: str = "euclidean",
    chunk_size: int = 1024,
    max_block_elements: int | None = None,
    memory_limit_bytes: int | None = None,
    semi_margin: float | None = None,
    semi_fallback: str = "hard",
    global_indices: Sequence[Tensor] | Tensor | None = None,
) -> MiningResult:
    """Functional mining-only wrapper."""
    loss_module = CrossShardTripletLoss(
        margin=margin,
        metric=metric,
        mining=mode,
        chunk_size=chunk_size,
        max_block_elements=max_block_elements,
        memory_limit_bytes=memory_limit_bytes,
        semi_margin=semi_margin,
        semi_fallback=semi_fallback,
    )
    return loss_module.mine(
        shard_embeddings,
        shard_labels,
        global_indices=global_indices,
    )


def global_reference_triplet_loss(
    embeddings: Tensor,
    labels: Tensor,
    *,
    margin: float = 1.0,
    metric: str = "euclidean",
    mining: str = "hard",
    reduction: str = "mean",
    distance_eps: float = 1e-12,
    cosine_eps: float = 1e-8,
    semi_margin: float | None = None,
    semi_fallback: str = "hard",
    return_result: bool = False,
) -> Tensor | tuple[Tensor, MiningResult]:
    """Straight single-path oracle that materializes the full distance matrix.

    This is intended for equivalence tests and baselines.  Production sharded
    code should use :class:`CrossShardTripletLoss`.
    """
    labels = labels.long().reshape(-1)
    with torch.no_grad():
        detached = embeddings.detach()
        if metric == "euclidean":
            full_distance = torch.cdist(detached, detached, p=2.0)
        elif metric == "cosine":
            normalized = F.normalize(detached, dim=1, p=2.0, eps=cosine_eps)
            full_distance = 1.0 - torch.mm(normalized, normalized.t())
        else:
            raise ValueError(f"unknown metric {metric!r}")

        n_samples = embeddings.shape[0]
        rows = torch.arange(n_samples, device=embeddings.device)
        same_label = labels[:, None] == labels[None, :]
        same_label.fill_diagonal_(False)
        different_label = labels[:, None] != labels[None, :]

        pos_available = same_label.any(dim=1)
        pos_max = full_distance.masked_fill(~same_label, float("-inf"))
        hard_positive_index = pos_max.argmax(dim=1)
        hard_positive_distance = full_distance[rows, hard_positive_index]

        neg_available = different_label.any(dim=1)
        neg_min = full_distance.masked_fill(~different_label, float("inf"))
        hard_negative_index = neg_min.argmin(dim=1)

        semi_upper_offset = margin if semi_margin is None else semi_margin
        semi_mask = (
            different_label
            & pos_available[:, None]
            & (full_distance > hard_positive_distance[:, None])
            & (
                full_distance
                < hard_positive_distance[:, None] + float(semi_upper_offset)
            )
        )
        semi_available = semi_mask.any(dim=1)
        semi_min = full_distance.masked_fill(~semi_mask, float("inf"))
        semi_negative_index = semi_min.argmin(dim=1)

        hard_valid = pos_available & neg_available
        hard_anchors = torch.nonzero(hard_valid, as_tuple=False).reshape(-1)
        hard_ref = (
            hard_anchors,
            hard_positive_index[hard_anchors],
            hard_negative_index[hard_anchors],
        )
        semi_anchors = torch.nonzero(semi_available, as_tuple=False).reshape(-1)
        semi_ref = (
            semi_anchors,
            hard_positive_index[semi_anchors],
            semi_negative_index[semi_anchors],
        )

        mode_kind = ChunkedGlobalMiner._normalize_mode(mining)
        device = embeddings.device
        if mode_kind == "hard":
            selected = hard_ref
            kind = torch.zeros(hard_anchors.numel(), dtype=torch.long, device=device)
        elif mode_kind == "semi" and semi_fallback == "skip":
            selected = semi_ref
            kind = torch.zeros(semi_anchors.numel(), dtype=torch.long, device=device)
        elif mode_kind == "semi":
            selected_negative = torch.where(
                semi_available, semi_negative_index, hard_negative_index
            )
            selected_anchors = hard_anchors
            selected = (
                selected_anchors,
                hard_positive_index[selected_anchors],
                selected_negative[selected_anchors],
            )
            kind = torch.zeros(selected_anchors.numel(), dtype=torch.long, device=device)
        else:
            selected = (
                torch.cat([hard_ref[0], semi_ref[0]], dim=0),
                torch.cat([hard_ref[1], semi_ref[1]], dim=0),
                torch.cat([hard_ref[2], semi_ref[2]], dim=0),
            )
            kind = torch.cat(
                [
                    torch.zeros(hard_anchors.numel(), dtype=torch.long, device=device),
                    torch.ones(semi_anchors.numel(), dtype=torch.long, device=device),
                ],
                dim=0,
            )

        result = MiningResult(
            anchor_indices=selected[0],
            positive_indices=selected[1],
            negative_indices=selected[2],
            mode=mode_kind,
            anchor_count=int(pos_available.sum()),
            triplet_count=int(selected[0].numel()),
            hard_anchor_indices=hard_ref[0],
            hard_positive_indices=hard_ref[1],
            hard_negative_indices=hard_ref[2],
            semi_anchor_indices=semi_ref[0],
            semi_positive_indices=semi_ref[1],
            semi_negative_indices=semi_ref[2],
            triplet_kind=kind,
            stats={"reference_full_matrix": 1},
        )

    if result.triplet_count == 0:
        if reduction == "none":
            return embeddings.new_zeros((0,)) if not return_result else (
                embeddings.new_zeros((0,)),
                result,
            )
        loss = embeddings.sum() * 0.0
        return (loss, result) if return_result else loss

    d_positive = stable_pairwise_distance(
        embeddings[result.anchor_indices],
        embeddings[result.positive_indices],
        metric=metric,
        eps=distance_eps,
        cosine_eps=cosine_eps,
    )
    d_negative = stable_pairwise_distance(
        embeddings[result.anchor_indices],
        embeddings[result.negative_indices],
        metric=metric,
        eps=distance_eps,
        cosine_eps=cosine_eps,
    )
    per_triplet = F.relu(
        d_positive - d_negative + torch.as_tensor(
            margin, dtype=d_positive.dtype, device=d_positive.device
        )
    )
    if reduction == "mean":
        loss = per_triplet.mean()
    elif reduction == "sum":
        loss = per_triplet.sum()
    else:
        loss = per_triplet
    return (loss, result) if return_result else loss


naive_global_triplet_loss = global_reference_triplet_loss


class MicroBatchAccumulator:
    """Divide micro-batch losses and perform gradient accumulation.

    Example::

        accumulator = MicroBatchAccumulator(optimizer, accumulation_steps=4)
        for micro_batch in loader:
            loss = criterion(*micro_batch)
            accumulator.backward(loss)
        accumulator.step()
    """

    def __init__(
        self,
        optimizer: torch.optim.Optimizer | None = None,
        accumulation_steps: int = 1,
    ) -> None:
        if accumulation_steps < 1:
            raise ValueError("accumulation_steps must be positive")
        self.optimizer = optimizer
        self.accumulation_steps = int(accumulation_steps)
        self.microbatch = 0

    def scaled_loss(self, loss: Tensor) -> Tensor:
        return loss / float(self.accumulation_steps)

    def backward(self, loss: Tensor, *, retain_graph: bool = False) -> None:
        self.scaled_loss(loss).backward(retain_graph=retain_graph)
        self.microbatch += 1

    def step(self) -> None:
        if self.optimizer is None:
            raise RuntimeError("no optimizer was supplied")
        self.optimizer.step()
        self.optimizer.zero_grad(set_to_none=True)
        self.microbatch = 0

    def zero_grad(self) -> None:
        if self.optimizer is not None:
            self.optimizer.zero_grad(set_to_none=True)
        self.microbatch = 0
