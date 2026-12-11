"""Hybrid row/column sharded CPU embedding-bag aggregation.

The module never materializes a ``(num_embeddings, embedding_dim)`` table.
Instead it owns one parameter per ``(row_block, column_block)`` pair.  Input
lookups are routed to the owning row block and each column block is reduced by
the corresponding PyTorch CPU embedding-bag kernel.

The implementation is deliberately stateless during ``forward`` (apart from
PyTorch's parameter graph) so concurrent calls with repeated indices are safe.
"""

from __future__ import annotations

from typing import List, Optional, Sequence, Tuple, Union

import torch
import torch.nn as nn
import torch.nn.functional as F

__all__ = [
    "HybridShardedEmbeddingBag",
    "HybridShardedSparseEmbeddingBag",
    "ShardedEmbeddingBag",
    "ShardedSparseEmbeddingBag",
    "HybridEmbeddingBag",
    "MixedShardedEmbeddingBag",
    "MixedShardedSparseEmbeddingBag",
    "ParallelEmbeddingBag",
    "DistributedEmbeddingBag",
    "DistributedSparseEmbeddingBag",
    "create_hybrid_sharded_embedding_bag",
    "build_hybrid_sharded_embedding_bag",
    "sharded_embedding_bag",
    "hybrid_embedding_bag",
    "mixed_sharded_embedding_bag",
]


_VALID_MODES = ("sum", "mean", "max")
_VALID_TIE_POLICIES = ("torch", "first", "all", "average")


def _as_sizes(spec: Union[int, Sequence[int]], total: int, name: str) -> List[int]:
    """Normalize an integer shard count or an explicit list of block sizes."""
    if isinstance(spec, bool):
        raise TypeError(f"{name} must be an int or a sequence of ints")
    if isinstance(spec, int):
        if spec <= 0:
            raise ValueError(f"{name} must be positive, got {spec}")
        if total <= 0:
            raise ValueError("num_embeddings and embedding_dim must be positive")
        if spec > total:
            raise ValueError(
                f"{name}={spec} would create empty blocks for size {total}"
            )
        base, remainder = divmod(total, spec)
        # Keep all blocks non-empty while keeping the largest block within one
        # element of ceil(total / shards).
        sizes = [base + (1 if i < remainder else 0) for i in range(spec)]
    else:
        sizes = [int(v) for v in spec]
        if not sizes:
            raise ValueError(f"{name} must not be empty")
        if any(v <= 0 for v in sizes):
            raise ValueError(f"{name} block sizes must be positive: {sizes}")
        if sum(sizes) != total:
            raise ValueError(
                f"{name} block sizes sum to {sum(sizes)}, expected {total}"
            )
    return sizes


def _offsets_from_sizes(sizes: Sequence[int], device: torch.device) -> torch.Tensor:
    offsets = torch.empty(len(sizes) + 1, dtype=torch.long, device=device)
    offsets[0] = 0
    running = 0
    for i, size in enumerate(sizes):
        running += int(size)
        offsets[i + 1] = running
    return offsets


def _bag_offsets(bags: torch.Tensor, num_bags: int) -> torch.Tensor:
    """CSR offsets (length num_bags + 1) for a token->bag mapping."""
    if bags.numel() == 0:
        return torch.zeros(
            num_bags + 1, dtype=torch.long, device=bags.device
        )
    counts = torch.bincount(bags, minlength=num_bags)
    return torch.cat(
        [
            torch.zeros(1, dtype=torch.long, device=bags.device),
            counts.cumsum(0),
        ],
        dim=0,
    )


class _SegmentMax(torch.autograd.Function):
    """Per-bag maximum with an explicit tie-gradient policy.

    This is used only for weighted max pooling and for non-default tie
    policies.  The regular max path delegates to PyTorch's embedding-bag max
    kernel so that it matches the single-table reference exactly.
    """

    @staticmethod
    def forward(
        ctx,
        values: torch.Tensor,
        bags: torch.Tensor,
        num_bags: int,
        tie_policy: str,
    ) -> torch.Tensor:
        num_bags = int(num_bags)
        width = values.size(1)
        neg_inf = float("-inf")
        out = torch.full(
            (num_bags, width),
            neg_inf,
            dtype=values.dtype,
            device=values.device,
        )
        if values.numel() != 0:
            out.index_reduce_(0, bags, values, "amax", include_self=True)
        counts = torch.bincount(bags, minlength=num_bags)
        if counts.numel() != 0:
            out[counts == 0] = 0
        ctx.save_for_backward(values, bags, out, counts)
        ctx.tie_policy = tie_policy
        return out

    @staticmethod
    def backward(ctx, grad_out: torch.Tensor):
        values, bags, out, counts = ctx.saved_tensors
        if values.numel() == 0:
            return values.new_zeros(values.shape), None, None, None

        # Equal to the per-bag maximum for every dimension.
        eq = values == out.index_select(0, bags)
        policy = ctx.tie_policy
        if policy == "all":
            weight = eq.to(grad_out.dtype)
        elif policy == "average":
            tie_count = torch.zeros_like(out)
            tie_count.index_add_(0, bags, eq.to(out.dtype))
            weight = eq.to(grad_out.dtype) / tie_count.index_select(
                0, bags
            ).clamp_min(1)
        else:
            # "torch" / "first": the earliest occurrence in flattened input
            # order receives the gradient, matching torch.max-style argmax.
            positions = torch.arange(
                values.size(0), dtype=torch.long, device=values.device
            )
            sentinel = values.size(0) + 1
            position_values = torch.where(
                eq,
                positions.unsqueeze(1).expand_as(eq),
                torch.full_like(eq, sentinel, dtype=torch.long),
            )
            first = torch.full_like(out, sentinel, dtype=torch.long)
            first.index_reduce_(
                0, bags, position_values, "amin", include_self=True
            )
            weight = (
                eq
                & (positions.unsqueeze(1) == first.index_select(0, bags))
            ).to(grad_out.dtype)

        grad_values = grad_out.index_select(0, bags) * weight
        return grad_values, None, None, None


class HybridShardedEmbeddingBag(nn.Module):
    """A CPU embedding-bag layer split across a row/column shard grid.

    Parameters
    ----------
    num_embeddings:
        Size of the global vocabulary.
    embedding_dim:
        Width of each embedding vector.
    row_shards:
        Number of row blocks, or an explicit sequence of positive row-block
        sizes.  Row blocks partition ``range(num_embeddings)`` in order.
    col_shards:
        Number of column blocks, or an explicit sequence of positive column
        block sizes.  Column blocks partition ``range(embedding_dim)`` in
        order.
    mode:
        ``"sum"``, ``"mean"``, or ``"max"``.
    padding_idx:
        Index excluded from reduction and from gradients.  Empty and
        all-padding bags produce zero vectors for every mode.
    sparse:
        If true, sum/mean shard gradients are sparse COO tensors.  PyTorch
        does not support sparse gradients for max pooling, so max gradients
        are dense shard blocks.
    include_last_offset:
        ``True`` treats ``offsets`` as CSR end offsets (length
        ``num_bags + 1``).  ``False`` treats them as bag starts (length
        ``num_bags``).  ``None`` (the default) auto-detects a final offset
        equal to the flattened input length.
    max_tie_policy:
        ``"torch"`` (default) reproduces PyTorch embedding-bag max selection
        semantics.  ``"first"`` selects the first tied occurrence,
        ``"all"`` sends the full gradient to every tied occurrence, and
        ``"average"`` divides the gradient evenly among tied occurrences.
        Weighted max pooling (not supported by native PyTorch embedding-bag)
        uses the same explicit policies, with ``"torch"`` mapped to
        ``"first"``.

    Notes
    -----
    No shard ever allocates the complete vocabulary.  The largest parameter
    is bounded by the largest row block times the largest column block.
    """

    def __init__(
        self,
        num_embeddings: int,
        embedding_dim: int,
        row_shards: Union[int, Sequence[int]] = 1,
        col_shards: Union[int, Sequence[int]] = 1,
        mode: str = "sum",
        padding_idx: Optional[int] = None,
        sparse: bool = False,
        include_last_offset: Optional[bool] = None,
        max_tie_policy: str = "torch",
        row_partition: Optional[Sequence[int]] = None,
        col_partition: Optional[Sequence[int]] = None,
        device: Optional[Union[str, torch.device]] = None,
        dtype: Optional[torch.dtype] = None,
        _weight: Optional[torch.Tensor] = None,
    ) -> None:
        super().__init__()
        num_embeddings = int(num_embeddings)
        embedding_dim = int(embedding_dim)
        if num_embeddings <= 0 or embedding_dim <= 0:
            raise ValueError("num_embeddings and embedding_dim must be positive")
        if mode not in _VALID_MODES:
            raise ValueError(f"mode must be one of {_VALID_MODES}, got {mode!r}")
        if max_tie_policy not in _VALID_TIE_POLICIES:
            raise ValueError(
                f"max_tie_policy must be one of {_VALID_TIE_POLICIES}, "
                f"got {max_tie_policy!r}"
            )
        if device is None:
            device = torch.device("cpu")
        else:
            device = torch.device(device)
        if device.type != "cpu":
            raise ValueError(
                "HybridShardedEmbeddingBag is CPU-only; got device="
                f"{device!r}"
            )
        device = torch.device("cpu")
        if dtype is None:
            dtype = torch.get_default_dtype()
        if not dtype.is_floating_point:
            raise TypeError("dtype must be a floating point dtype")

        if row_partition is not None:
            if row_shards not in (1, None):
                # Explicit partition wins, but reject obviously conflicting
                # requests instead of silently ignoring a shard count.
                row_count = (
                    row_shards
                    if isinstance(row_shards, int)
                    else len(row_shards)
                )
                if row_count != len(row_partition):
                    raise ValueError(
                        "row_shards and row_partition describe different "
                        "numbers of blocks"
                    )
            row_shards = row_partition
        if col_partition is not None:
            if col_shards not in (1, None):
                col_count = (
                    col_shards
                    if isinstance(col_shards, int)
                    else len(col_shards)
                )
                if col_count != len(col_partition):
                    raise ValueError(
                        "col_shards and col_partition describe different "
                        "numbers of blocks"
                    )
            col_shards = col_partition

        self.num_embeddings = num_embeddings
        self.embedding_dim = embedding_dim
        self.mode = mode
        self.sparse = bool(sparse)
        self.include_last_offset = include_last_offset
        self.max_tie_policy = max_tie_policy

        self.row_sizes = _as_sizes(row_shards, num_embeddings, "row_shards")
        self.col_sizes = _as_sizes(col_shards, embedding_dim, "col_shards")
        self.row_shard_count = len(self.row_sizes)
        self.col_shard_count = len(self.col_sizes)
        self.register_buffer(
            "row_offsets", _offsets_from_sizes(self.row_sizes, device)
        )
        self.register_buffer(
            "col_offsets", _offsets_from_sizes(self.col_sizes, device)
        )

        if padding_idx is None or padding_idx < 0:
            self.padding_idx = None
        else:
            padding_idx = int(padding_idx)
            if padding_idx >= num_embeddings:
                raise ValueError(
                    f"padding_idx={padding_idx} is outside the vocabulary"
                )
            self.padding_idx = padding_idx

        shard_tables: List[nn.ParameterList] = []
        for row_size in self.row_sizes:
            row: List[nn.Parameter] = []
            for col_size in self.col_sizes:
                row.append(
                    nn.Parameter(
                        torch.empty(
                            int(row_size),
                            int(col_size),
                            dtype=dtype,
                            device=device,
                        )
                    )
                )
            shard_tables.append(nn.ParameterList(row))
        self.shard_tables = nn.ModuleList(shard_tables)

        self.reset_parameters()
        if _weight is not None:
            self.copy_from_full_weight(_weight)

    # ------------------------------------------------------------------
    # Parameter helpers
    # ------------------------------------------------------------------
    def reset_parameters(self) -> None:
        with torch.no_grad():
            for table in self.shard_parameters():
                table.normal_()
            if self.padding_idx is not None:
                row_index = 0
                for i in range(self.row_shard_count):
                    if int(self.row_offsets[i].item()) <= self.padding_idx < int(
                        self.row_offsets[i + 1].item()
                    ):
                        row_index = i
                        break
                local_row = self.padding_idx - int(
                    self.row_offsets[row_index].item()
                )
                for j in range(self.col_shard_count):
                    self.shard_tables[row_index][j][local_row].zero_()

    def shard_parameters(self) -> List[nn.Parameter]:
        return [table for row in self.shard_tables for table in row]

    def shard(self, row_block: int, col_block: int) -> nn.Parameter:
        return self.shard_tables[row_block][col_block]

    @property
    def tables(self) -> List[List[nn.Parameter]]:
        """The shard parameters as ``tables[row_block][column_block]``."""
        return [[row[j] for j in range(self.col_shard_count)] for row in self.shard_tables]

    @property
    def weight_shards(self) -> List[List[nn.Parameter]]:
        return self.tables

    @property
    def shards(self) -> List[List[nn.Parameter]]:
        return self.tables

    @property
    def row_shards(self) -> int:
        return self.row_shard_count

    @property
    def col_shards(self) -> int:
        return self.col_shard_count

    @property
    def row_blocks(self) -> List[int]:
        return list(self.row_sizes)

    @property
    def col_blocks(self) -> List[int]:
        return list(self.col_sizes)

    @property
    def flat_shards(self) -> List[nn.Parameter]:
        return list(self.shard_parameters())

    @property
    def num_shards(self) -> int:
        return self.row_shard_count * self.col_shard_count

    def shard_slices(self) -> Tuple[List[slice], List[slice]]:
        row_slices = [
            slice(
                int(self.row_offsets[i].item()),
                int(self.row_offsets[i + 1].item()),
            )
            for i in range(self.row_shard_count)
        ]
        col_slices = [
            slice(
                int(self.col_offsets[j].item()),
                int(self.col_offsets[j + 1].item()),
            )
            for j in range(self.col_shard_count)
        ]
        return row_slices, col_slices

    @torch.no_grad()
    def copy_from_full_weight(self, weight: torch.Tensor) -> None:
        """Copy a full reference table into the shards.

        This helper is intended for tests and migration.  The module itself
        still stores only the shard blocks after the call.
        """
        if tuple(weight.shape) != (self.num_embeddings, self.embedding_dim):
            raise ValueError(
                "weight shape must be "
                f"{(self.num_embeddings, self.embedding_dim)}, got "
                f"{tuple(weight.shape)}"
            )
        row_slices, col_slices = self.shard_slices()
        with torch.no_grad():
            for i, rs in enumerate(row_slices):
                for j, cs in enumerate(col_slices):
                    table = self.shard_tables[i][j]
                    table.copy_(weight[rs, cs].to(table.device, table.dtype))

    copy_from_full = copy_from_full_weight
    load_from_full_weight = copy_from_full_weight

    @torch.no_grad()
    def copy_from_shards(
        self, shards: Sequence[Sequence[torch.Tensor]]
    ) -> None:
        """Copy an existing ``[row_block][column_block]`` grid into the module."""
        if len(shards) != self.row_shard_count:
            raise ValueError("shard grid has the wrong number of row blocks")
        with torch.no_grad():
            for i, row in enumerate(shards):
                if len(row) != self.col_shard_count:
                    raise ValueError(
                        "shard grid has the wrong number of column blocks"
                    )
                for j, value in enumerate(row):
                    table = self.shard_tables[i][j]
                    if tuple(value.shape) != tuple(table.shape):
                        raise ValueError(
                            f"shard ({i}, {j}) has shape {tuple(value.shape)}, "
                            f"expected {tuple(table.shape)}"
                        )
                    table.copy_(value.to(table.device, table.dtype))

    # ------------------------------------------------------------------
    # Input normalization
    # ------------------------------------------------------------------
    def _resolve_offsets(
        self,
        offsets: torch.Tensor,
        num_indices: int,
        include_last_offset: Optional[bool],
    ) -> Tuple[torch.Tensor, torch.Tensor]:
        if not isinstance(offsets, torch.Tensor):
            offsets = torch.as_tensor(offsets, dtype=torch.long)
        offsets = offsets.to(dtype=torch.long)
        if offsets.dim() != 1:
            raise ValueError("offsets must be a 1D tensor")
        if offsets.numel() == 0:
            raise ValueError("offsets must contain at least one value")
        if int(offsets[0].item()) != 0:
            raise ValueError("offsets[0] must be 0")

        if include_last_offset is None:
            # Common CSR layout.  For the ambiguous single-offset case we
            # treat it as a bag start, which also handles an empty bag.
            include_last_offset = (
                offsets.numel() >= 2
                and int(offsets[-1].item()) == num_indices
            )
        include_last_offset = bool(include_last_offset)

        if include_last_offset:
            starts = offsets[:-1]
            ends = offsets[1:]
        else:
            starts = offsets
            ends = torch.cat(
                [
                    offsets[1:],
                    offsets.new_tensor([num_indices]),
                ],
                dim=0,
            )

        if starts.numel() == 0:
            return starts, ends
        if bool((ends < starts).any().item()):
            raise ValueError("offsets must be non-decreasing")
        if include_last_offset and int(ends[-1].item()) != num_indices:
            raise ValueError(
                "the final CSR offset must equal the input length"
            )
        if int(starts[-1].item()) > num_indices or int(ends[-1].item()) > num_indices:
            raise ValueError("offsets point past the end of input")
        if bool((ends > num_indices).any().item()):
            raise ValueError("offsets point past the end of input")
        return starts, ends

    # ------------------------------------------------------------------
    # Forward
    # ------------------------------------------------------------------
    def _empty_output(
        self, num_bags: int, device: torch.device
    ) -> torch.Tensor:
        out = torch.zeros(
            (num_bags, self.embedding_dim),
            dtype=self.dtype,
            device=device,
        )
        # Keep the autograd graph alive for a fully empty/all-padding batch so
        # that ``out.sum().backward()`` does not fail.  The zero anchor touches
        # only one shard scalar and adds no dense table allocation.
        if torch.is_grad_enabled() and any(
            p.requires_grad for p in self.shard_parameters()
        ):
            out = out + self.shard_tables[0][0][0, 0] * 0.0
        return out

    def forward(
        self,
        input: torch.Tensor,
        offsets: Optional[torch.Tensor] = None,
        per_sample_weights: Optional[torch.Tensor] = None,
        include_last_offset: Optional[bool] = None,
    ) -> torch.Tensor:
        if not isinstance(input, torch.Tensor):
            input = torch.as_tensor(input, dtype=torch.long)
        if input.dim() not in (1, 2):
            raise ValueError("input must be 1D packed indices or 2D padded bags")
        if input.dtype not in (
            torch.int64,
            torch.int32,
            torch.int16,
            torch.uint8,
        ):
            raise TypeError("input must contain integer indices")

        device = input.device
        table_device = self.shard_tables[0][0].device
        if device != table_device:
            raise ValueError(
                f"input is on {device}, but the embedding shards are on "
                f"{table_device}"
            )

        if input.dim() == 2:
            if offsets is not None:
                raise ValueError("offsets must be None when input is 2D")
            num_bags, bag_width = input.shape
            flat = input.reshape(-1).to(torch.long)
            if bag_width == 0:
                bag_ids = torch.empty(0, dtype=torch.long, device=device)
            else:
                bag_ids = torch.arange(
                    num_bags, dtype=torch.long, device=device
                ).repeat_interleave(bag_width)
        else:
            flat = input.to(torch.long)
            if offsets is None:
                raise ValueError(
                    "offsets must be provided for 1D packed input"
                )
            else:
                if include_last_offset is None:
                    include_last_offset = self.include_last_offset
                if not isinstance(offsets, torch.Tensor):
                    offsets = torch.as_tensor(
                        offsets, dtype=torch.long, device=device
                    )
                starts, ends = self._resolve_offsets(
                    offsets.to(device), flat.numel(), include_last_offset
                )
                num_bags = int(starts.numel())
                lengths = ends - starts
                if lengths.numel() == 0:
                    bag_ids = torch.empty(
                        0, dtype=torch.long, device=device
                    )
                else:
                    bag_ids = torch.repeat_interleave(
                        torch.arange(
                            num_bags, dtype=torch.long, device=device
                        ),
                        lengths,
                    )

        if flat.numel() != 0:
            min_index = int(flat.min().item())
            max_index = int(flat.max().item())
            if min_index < 0 or max_index >= self.num_embeddings:
                raise IndexError(
                    f"embedding index out of range [{min_index}, "
                    f"{max_index}] for num_embeddings={self.num_embeddings}"
                )

        if per_sample_weights is not None:
            if not isinstance(per_sample_weights, torch.Tensor):
                per_sample_weights = torch.as_tensor(
                    per_sample_weights, dtype=self.dtype, device=device
                )
            weights = per_sample_weights.to(device=device, dtype=self.dtype)
            if tuple(weights.shape) != tuple(input.shape):
                raise ValueError(
                    "per_sample_weights must have the same shape as input, "
                    f"got {tuple(weights.shape)} vs {tuple(input.shape)}"
                )
            weights_flat = weights.reshape(-1)
        else:
            weights_flat = None

        if self.padding_idx is None:
            valid = torch.ones_like(flat, dtype=torch.bool)
        else:
            valid = flat != self.padding_idx

        indices = flat[valid]
        bags = bag_ids[valid]
        weights = (
            weights_flat[valid] if weights_flat is not None else None
        )

        if num_bags == 0:
            return self._empty_output(0, device)
        if indices.numel() == 0:
            return self._empty_output(num_bags, device)

        row_offsets = self.row_offsets.to(device=device)
        row_ids = torch.bucketize(indices, row_offsets, right=True) - 1
        # Guard against a malformed boundary mapping.
        row_ids = row_ids.clamp_(0, self.row_shard_count - 1)

        counts = torch.bincount(bags, minlength=num_bags)
        nonempty_bags = counts > 0
        row_counts = torch.bincount(
            row_ids, minlength=self.row_shard_count
        )

        # Stable sort by row block.  This preserves the original token order
        # (and therefore bag contiguity) inside every row block while avoiding
        # R full-size boolean masks.  With one row block no sort is needed.
        if self.row_shard_count == 1:
            sorted_indices = indices
            sorted_bags = bags
            sorted_weights = weights
        else:
            order = torch.argsort(row_ids, stable=True)
            sorted_indices = indices[order]
            sorted_bags = bags[order]
            sorted_weights = weights[order] if weights is not None else None

        # Compact each row block once; both sum/mean and max reuse it.
        locals_: List[
            Optional[Tuple[torch.Tensor, torch.Tensor, Optional[torch.Tensor], torch.Tensor, torch.Tensor]]
        ] = []
        cursor = 0
        for i in range(self.row_shard_count):
            block_size = int(row_counts[i].item())
            if block_size == 0:
                locals_.append(None)
                continue
            block = slice(cursor, cursor + block_size)
            row_start = int(row_offsets[i].item())
            local_ids = sorted_indices[block] - row_start
            local_bags = sorted_bags[block]
            local_weights = (
                sorted_weights[block] if sorted_weights is not None else None
            )
            local_offsets = _bag_offsets(local_bags, num_bags)
            has_tokens = torch.bincount(
                local_bags, minlength=num_bags
            ) > 0
            locals_.append(
                (
                    local_ids.contiguous(),
                    local_bags,
                    local_weights,
                    local_offsets,
                    has_tokens,
                )
            )
            cursor += block_size

        if self.mode in ("sum", "mean"):
            return self._forward_sum_mean(
                locals_,
                counts,
            )
        return self._forward_max(
            locals_,
            indices,
            bags,
            weights,
            nonempty_bags,
            row_offsets,
            num_bags,
        )

    def _forward_sum_mean(
        self,
        locals_: Sequence[
            Optional[
                Tuple[torch.Tensor, torch.Tensor, Optional[torch.Tensor], torch.Tensor, torch.Tensor]
            ]
        ],
        counts: torch.Tensor,
    ) -> torch.Tensor:
        col_outs: List[torch.Tensor] = []
        same_sparse = self.sparse
        for j in range(self.col_shard_count):
            partials: List[torch.Tensor] = []
            for i, local in enumerate(locals_):
                if local is None:
                    continue
                local_ids, _, local_weights, local_offsets, _ = local
                partials.append(
                    F.embedding_bag(
                        local_ids,
                        self.shard_tables[i][j],
                        local_offsets,
                        mode="sum",
                        sparse=same_sparse,
                        per_sample_weights=local_weights,
                        include_last_offset=True,
                        padding_idx=-1,
                    )
                )
            if not partials:
                # indices.numel() != 0 guarantees at least one row block.
                raise RuntimeError("internal error: no row-block contributions")
            col_out = partials[0]
            for partial in partials[1:]:
                col_out = col_out + partial
            col_outs.append(col_out)

        out = (
            col_outs[0]
            if len(col_outs) == 1
            else torch.cat(col_outs, dim=1)
        )
        if self.mode == "mean":
            denominator = counts.clamp_min(1).to(out.dtype).unsqueeze(1)
            out = out / denominator
        return out

    def _forward_max(
        self,
        locals_: Sequence[
            Optional[
                Tuple[torch.Tensor, torch.Tensor, Optional[torch.Tensor], torch.Tensor, torch.Tensor]
            ]
        ],
        indices: torch.Tensor,
        bags: torch.Tensor,
        weights: Optional[torch.Tensor],
        nonempty_bags: torch.Tensor,
        row_offsets: torch.Tensor,
        num_bags: int,
    ) -> torch.Tensor:
        # Native CPU embedding-bag max does not accept per-sample weights and
        # never supports sparse gradients.  It is still the reference for
        # unweighted max.
        if weights is not None or self.max_tie_policy != "torch":
            policy = (
                "first"
                if weights is not None and self.max_tie_policy == "torch"
                else self.max_tie_policy
            )
            unique_ids, inverse = torch.unique(
                indices, sorted=True, return_inverse=True
            )
            col_outs: List[torch.Tensor] = []
            for j in range(self.col_shard_count):
                compact = self._compact_column(
                    j, unique_ids, row_offsets
                )
                values = compact.index_select(0, inverse)
                if weights is not None:
                    values = values * weights.unsqueeze(1)
                col_out = _SegmentMax.apply(
                    values, bags, num_bags, policy
                )
                col_out = torch.where(
                    nonempty_bags.unsqueeze(1),
                    col_out,
                    torch.zeros_like(col_out),
                )
                col_outs.append(col_out)
            return (
                col_outs[0]
                if len(col_outs) == 1
                else torch.cat(col_outs, dim=1)
            )

        unique_ids = None
        inverse = None
        col_outs = []
        for j in range(self.col_shard_count):
            partials: List[torch.Tensor] = []
            for i, local in enumerate(locals_):
                if local is None:
                    continue
                local_ids, _, _, local_offsets, has_tokens = local
                partial = F.embedding_bag(
                    local_ids,
                    self.shard_tables[i][j],
                    local_offsets,
                    mode="max",
                    sparse=False,
                    per_sample_weights=None,
                    include_last_offset=True,
                    padding_idx=-1,
                )
                partial = partial.masked_fill(
                    ~has_tokens.unsqueeze(1), float("-inf")
                )
                partials.append(partial)

            stacked = torch.stack(partials, dim=0)
            global_max = stacked.amax(dim=0)
            ties = (
                (stacked == global_max.unsqueeze(0)).sum(dim=0) > 1
            ) & nonempty_bags.unsqueeze(1)

            if bool(ties.any().item()):
                if unique_ids is None:
                    unique_ids, inverse = torch.unique(
                        indices, sorted=True, return_inverse=True
                    )
                # Re-run exactly one column block through the native kernel
                # on a compact unique-row table.  This preserves PyTorch's
                # full-table max tie selection across row shards.
                compact = self._compact_column(
                    j, unique_ids, row_offsets
                )
                col_out = F.embedding_bag(
                    inverse,
                    compact,
                    _bag_offsets(bags, num_bags),
                    mode="max",
                    sparse=False,
                    per_sample_weights=None,
                    include_last_offset=True,
                    padding_idx=-1,
                )
            else:
                col_out = global_max

            col_out = torch.where(
                nonempty_bags.unsqueeze(1),
                col_out,
                torch.zeros_like(col_out),
            )
            col_outs.append(col_out)

        return (
            col_outs[0]
            if len(col_outs) == 1
            else torch.cat(col_outs, dim=1)
        )

    def _compact_column(
        self,
        col_block: int,
        unique_ids: torch.Tensor,
        row_offsets: torch.Tensor,
    ) -> torch.Tensor:
        """Gather the unique input rows for one column block.

        The compact table is batch-dependent (at most one row per unique
        index in the input), never the full vocabulary.
        """
        pieces: List[torch.Tensor] = []
        for i in range(self.row_shard_count):
            start = int(row_offsets[i].item())
            end = int(row_offsets[i + 1].item())
            in_block = (unique_ids >= start) & (unique_ids < end)
            if bool(in_block.any().item()):
                local = unique_ids[in_block] - start
                pieces.append(
                    self.shard_tables[i][col_block].index_select(0, local)
                )
        if not pieces:
            return self.shard_tables[0][col_block].new_empty(
                (0, int(self.col_sizes[col_block]))
            )
        compact = pieces[0] if len(pieces) == 1 else torch.cat(pieces, dim=0)
        if compact.size(0) != unique_ids.numel():
            raise RuntimeError(
                "internal error: compact row table does not match unique ids"
            )
        return compact

    # ------------------------------------------------------------------
    # Misc
    # ------------------------------------------------------------------
    @property
    def dtype(self) -> torch.dtype:
        return self.shard_tables[0][0].dtype

    @property
    def device(self) -> torch.device:
        return self.shard_tables[0][0].device

    def extra_repr(self) -> str:
        return (
            f"{self.num_embeddings}, {self.embedding_dim}, "
            f"row_shards={self.row_sizes}, col_shards={self.col_sizes}, "
            f"mode={self.mode!r}, padding_idx={self.padding_idx}, "
            f"sparse={self.sparse}, max_tie_policy={self.max_tie_policy!r}"
        )

    @classmethod
    def from_full_weight(
        cls,
        weight: torch.Tensor,
        row_shards: Union[int, Sequence[int]] = 1,
        col_shards: Union[int, Sequence[int]] = 1,
        **kwargs,
    ) -> "HybridShardedEmbeddingBag":
        module = cls(
            int(weight.shape[0]),
            int(weight.shape[1]),
            row_shards,
            col_shards,
            dtype=weight.dtype,
            device=weight.device,
            **kwargs,
        )
        module.copy_from_full_weight(weight)
        return module

    @classmethod
    def from_shards(
        cls,
        shards: Sequence[Sequence[torch.Tensor]],
        **kwargs,
    ) -> "HybridShardedEmbeddingBag":
        row_sizes = [int(row[0].shape[0]) for row in shards]
        col_sizes = [int(value.shape[1]) for value in shards[0]]
        first = shards[0][0]
        module = cls(
            sum(row_sizes),
            sum(col_sizes),
            row_shards=row_sizes,
            col_shards=col_sizes,
            dtype=first.dtype,
            device=first.device,
            **kwargs,
        )
        module.copy_from_shards(shards)
        return module


# Friendly aliases used by different recommendation stacks.
ShardedEmbeddingBag = HybridShardedEmbeddingBag
HybridEmbeddingBag = HybridShardedEmbeddingBag
MixedShardedEmbeddingBag = HybridShardedEmbeddingBag
ParallelEmbeddingBag = HybridShardedEmbeddingBag
ShardedSparseEmbeddingBag = HybridShardedEmbeddingBag
DistributedEmbeddingBag = HybridShardedEmbeddingBag
HybridShardedSparseEmbeddingBag = HybridShardedEmbeddingBag
MixedShardedSparseEmbeddingBag = HybridShardedEmbeddingBag
DistributedSparseEmbeddingBag = HybridShardedEmbeddingBag


def create_hybrid_sharded_embedding_bag(
    num_embeddings: int,
    embedding_dim: int,
    row_shards: Union[int, Sequence[int]] = 1,
    col_shards: Union[int, Sequence[int]] = 1,
    **kwargs,
) -> HybridShardedEmbeddingBag:
    """Factory mirroring the class constructor."""
    return HybridShardedEmbeddingBag(
        num_embeddings,
        embedding_dim,
        row_shards,
        col_shards,
        **kwargs,
    )


build_hybrid_sharded_embedding_bag = create_hybrid_sharded_embedding_bag


def sharded_embedding_bag(*args, **kwargs) -> HybridShardedEmbeddingBag:
    """Functional alias for constructing the sharded embedding bag."""
    return HybridShardedEmbeddingBag(*args, **kwargs)


hybrid_embedding_bag = sharded_embedding_bag
mixed_sharded_embedding_bag = sharded_embedding_bag

