"""Grouped, slot-routed heterogeneous multi-adapter batch engine.

Execution model
---------------
1. Every request is resolved to a unique compute slot through
   :func:`hetero_lora.routing.build_routing`, so shuffled arrival order and
   explicit slot tables never change which scale/adapter a request receives.
2. Shared base projection: all valid token rows of all slots are packed into
   one matrix and multiplied by the shared base weight once.  Variable token
   counts are handled with per-slot offsets (no token padding).
3. Adapter deltas are grouped by adapter identity.  Each group is evaluated
   with its own exact rank ``r``: the packed down-projection intermediate has
   shape ``(group_tokens, r)`` -- no group is padded to the batch maximum rank.
4. Per-request scaling is applied through a per-token scale vector built from
   the routed slot table, then group blocks are scattered back to the exact
   global token ranges.  Rank-0 / adapter-less slots only receive base output.
5. Feature-split mode reduces contiguous input-feature shards explicitly,
   simulating a split-feature / sharded-feature execution layout.
"""

from __future__ import annotations

from typing import Any, Optional, Sequence

import numpy as np

from .routing import build_routing
from .types import BatchRequest, BatchResult, LoRAAdapter


def to_numpy(value: Any) -> np.ndarray:
    """Convert NumPy array-likes and CPU torch tensors to NumPy."""
    if value is None:
        return None
    if hasattr(value, "detach") and hasattr(value, "cpu") and hasattr(value, "numpy"):
        try:
            return value.detach().cpu().numpy()
        except RuntimeError:
            return np.asarray(value.detach().cpu())
    return np.asarray(value)


def _restore_backend(array: np.ndarray, template: Any, compute_dtype: Optional[np.dtype]) -> Any:
    """Wrap a NumPy result back into the tensor kind of ``template``."""
    result = np.ascontiguousarray(array)
    if compute_dtype is not None and template is not None:
        template_array = to_numpy(template)
        if template_array.dtype != result.dtype:
            result = result.astype(template_array.dtype, copy=False)
    if hasattr(template, "detach") and hasattr(template, "cpu"):
        try:
            import torch  # type: ignore

            tensor = torch.from_numpy(result)
            template_dtype = getattr(template, "dtype", None)
            if template_dtype is not None and tensor.dtype != template_dtype:
                tensor = tensor.to(template_dtype)
            return tensor
        except Exception:
            return result
    return result


class HeteroLoRABatchEngine:
    """Run mixed-rank LoRA requests through aligned grouped GEMMs on CPU."""

    def __init__(
        self,
        base_weight: np.ndarray,
        *,
        feature_split: Any = None,
        compute_dtype: Any = None,
    ) -> None:
        weight = to_numpy(base_weight)
        if weight.ndim != 2:
            raise ValueError(f"base_weight must be 2-D (out_features, in_features), got {weight.shape}")
        self.base_weight = weight
        self.out_features, self.in_features = (int(weight.shape[0]), int(weight.shape[1]))
        self.feature_split = feature_split
        self.compute_dtype = np.dtype(compute_dtype) if compute_dtype is not None else None

    # ------------------------------------------------------------------ public
    def forward(self, requests: Sequence[BatchRequest]) -> BatchResult:
        """Execute a batch of :class:`BatchRequest` and align outputs."""
        requests = list(requests)
        plan = build_routing(
            requests,
            feature_split=self.feature_split,
            in_features=self.in_features,
            out_features=self.out_features,
        )
        outputs_by_slot = self._compute_by_slot(requests, plan)

        outputs_in_request_order = [None] * plan.num_requests  # type: ignore[list-item]
        for route in plan.routes:
            outputs_in_request_order[route.request_index] = outputs_by_slot[route.slot]

        backends = {
            "torch" if hasattr(request.hidden_states, "detach") else "numpy"
            for request in requests
        }
        backend = "torch" if backends == {"torch"} else "numpy"
        result_dtype = outputs_by_slot[0].dtype if outputs_by_slot else self.base_weight.dtype
        return BatchResult(
            outputs=outputs_in_request_order,
            outputs_by_slot=outputs_by_slot,
            request_ids=tuple(request.request_id for request in requests),
            routing=plan,
            dtype=result_dtype,
            backend=backend,
        )

    def forward_arrays(
        self,
        hidden_states: Sequence[np.ndarray],
        adapters: Optional[Sequence[Optional[LoRAAdapter]]] = None,
        scales: Optional[Sequence[float]] = None,
        *,
        request_ids: Optional[Sequence[Any]] = None,
        slots: Optional[Sequence[int]] = None,
        lengths: Optional[Sequence[int]] = None,
        feature_shards: Optional[Sequence[Optional[Sequence[np.ndarray]]]] = None,
    ) -> list:
        """Convenience API over plain per-request ``(tokens, features)`` arrays.

        Returns a list aligned with ``hidden_states`` (logical request order).
        """
        count = len(hidden_states)
        if adapters is not None and len(adapters) != count:
            raise ValueError("adapters length must match hidden_states")
        if scales is not None and len(scales) != count:
            raise ValueError("scales length must match hidden_states")
        if slots is not None and len(slots) != count:
            raise ValueError("slots length must match hidden_states")
        if lengths is not None and len(lengths) != count:
            raise ValueError("lengths length must match hidden_states")
        requests = []
        for index, hidden in enumerate(hidden_states):
            requests.append(
                BatchRequest(
                    hidden_states=hidden,
                    adapter=None if adapters is None else adapters[index],
                    scale=None if scales is None else scales[index],
                    request_id=(request_ids[index] if request_ids is not None else index),
                    slot=None if slots is None else slots[index],
                    length=None if lengths is None else lengths[index],
                    feature_shards=None if feature_shards is None else feature_shards[index],
                )
            )
        return self.forward(requests).outputs

    def forward_packed(
        self,
        hidden_states: np.ndarray,
        adapters: Optional[Sequence[Optional[LoRAAdapter]]] = None,
        scales: Optional[Sequence[float]] = None,
        *,
        lengths: Optional[Sequence[int]] = None,
        slot_routing: Optional[Sequence[int]] = None,
        request_ids: Optional[Sequence[Any]] = None,
    ) -> BatchResult:
        """Execute a stacked ``(batch, tokens, features)`` tensor.

        Rows are compute slots.  ``slot_routing`` is an optional permutation
        where ``slot_routing[request_index] = slot``; without it logical
        request order equals slot/row order.
        """
        packed = to_numpy(hidden_states)
        if packed.ndim != 3:
            raise ValueError(
                f"forward_packed expects (batch, tokens, features), got {packed.shape}"
            )
        batch_size, token_count, feature_count = packed.shape
        if feature_count != self.in_features:
            raise ValueError(
                f"packed feature dim {feature_count} != base in_features {self.in_features}"
            )
        valid_lengths = [token_count] * batch_size if lengths is None else list(lengths)
        if len(valid_lengths) != batch_size:
            raise ValueError("lengths must have one entry per packed row")
        if adapters is not None and len(adapters) != batch_size:
            raise ValueError("adapters must have one entry per packed row")
        if scales is not None and len(scales) != batch_size:
            raise ValueError("scales must have one entry per packed row")

        if slot_routing is None:
            requests = [
                BatchRequest(
                    hidden_states=hidden_states[slot],
                    adapter=None if adapters is None else adapters[slot],
                    scale=None if scales is None else scales[slot],
                    request_id=(request_ids[slot] if request_ids is not None else slot),
                    slot=slot,
                    length=valid_lengths[slot],
                )
                for slot in range(batch_size)
            ]
        else:
            route = [int(value) for value in slot_routing]
            if sorted(route) != list(range(batch_size)):
                raise ValueError(
                    "slot_routing must be a permutation of 0..batch_size-1, got "
                    f"{route}"
                )
            requests = []
            for request_index, slot in enumerate(route):
                requests.append(
                    BatchRequest(
                        hidden_states=hidden_states[slot],
                        adapter=None if adapters is None else adapters[request_index],
                        scale=None if scales is None else scales[request_index],
                        request_id=(
                            request_ids[request_index] if request_ids is not None else request_index
                        ),
                        slot=slot,
                        length=valid_lengths[slot],
                    )
                )
        return self.forward(requests)

    # ------------------------------------------------------------- core math
    def _cast(self, array: np.ndarray) -> np.ndarray:
        if self.compute_dtype is not None:
            return array.astype(self.compute_dtype, copy=False)
        return array

    def _compute_by_slot(self, requests: Sequence[BatchRequest], plan) -> list:
        slot_count = plan.num_slots
        partition = plan.feature_partition
        weight = self._cast(self.base_weight)
        out_features = self.out_features

        slot_hidden = [None] * slot_count
        slot_length = [0] * slot_count
        slot_shards = [None] * slot_count
        slot_adapter = [None] * slot_count
        slot_scale = [0.0] * slot_count
        slot_template = [None] * slot_count

        for request_index, request in enumerate(requests):
            route = plan.routes[request_index]
            slot = route.slot
            slot_hidden[slot] = to_numpy(request.hidden_states)
            slot_length[slot] = route.length
            slot_adapter[slot] = request.adapter
            slot_scale[slot] = route.scale
            slot_template[slot] = request.hidden_states
            if request.feature_shards is not None:
                slot_shards[slot] = tuple(to_numpy(shard) for shard in request.feature_shards)

        offsets = np.zeros(slot_count, dtype=np.int64)
        token_cursor = 0
        for slot in range(slot_count):
            offsets[slot] = token_cursor
            token_cursor += slot_length[slot]
        total_tokens = token_cursor

        def shard_array(slot: int, shard_index: int) -> np.ndarray:
            if slot_shards[slot] is not None:
                return slot_shards[slot][shard_index]
            start, stop = partition[shard_index]
            return slot_hidden[slot][:, start:stop]

        # Shared base projection over the packed token stream, reduced over
        # feature shards when feature-split simulation is enabled.
        packed_output = None
        for shard_index, (start, stop) in enumerate(partition):
            pieces = [
                self._cast(shard_array(slot, shard_index)[: slot_length[slot]])
                for slot in range(slot_count)
            ]
            packed_features = np.concatenate(pieces, axis=0)
            weight_shard = weight[:, start:stop]
            partial = packed_features @ weight_shard.T
            if packed_output is None:
                packed_output = np.zeros(
                    (total_tokens, out_features), dtype=partial.dtype
                )
            packed_output += partial

        # Exact-rank adapter groups.  Each group uses only its own rank width.
        for group in plan.groups:
            adapter: LoRAAdapter = slot_adapter[group.slots[0]]
            matrix_a = self._cast(adapter.lora_A)
            matrix_b = self._cast(adapter.lora_B)

            rank_hidden = None
            for shard_index, (start, stop) in enumerate(partition):
                pieces = [
                    self._cast(shard_array(slot, shard_index)[: slot_length[slot]])
                    for slot in group.slots
                ]
                group_features = np.concatenate(pieces, axis=0)
                a_shard = matrix_a[:, start:stop]
                rank_partial = group_features @ a_shard.T
                if rank_hidden is None:
                    rank_hidden = rank_partial
                else:
                    rank_hidden = rank_hidden + rank_partial

            group_delta = rank_hidden @ matrix_b.T

            scale_pieces = [
                np.full(
                    slot_length[slot],
                    slot_scale[slot],
                    dtype=group_delta.dtype,
                )
                for slot in group.slots
            ]
            routed_scales = np.concatenate(scale_pieces, axis=0)
            # The scale vector is aligned token-by-token with this group's
            # packed blocks; it is never carried over from an adjacent slot.
            group_delta *= routed_scales[:, None]

            block_cursor = 0
            for slot in group.slots:
                length = slot_length[slot]
                global_start = int(offsets[slot])
                packed_output[global_start : global_start + length, :] += (
                    group_delta[block_cursor : block_cursor + length, :]
                )
                block_cursor += length

        outputs_by_slot = []
        for slot in range(slot_count):
            length = slot_length[slot]
            start = int(offsets[slot])
            slot_output = packed_output[start : start + length, :]
            outputs_by_slot.append(
                _restore_backend(slot_output, slot_template[slot], self.compute_dtype)
            )
        return outputs_by_slot


def hetero_lora_batch_forward(
    hidden_states: Any,
    base_weight: np.ndarray,
    adapters: Optional[Sequence[Optional[LoRAAdapter]]] = None,
    scales: Optional[Sequence[float]] = None,
    *,
    feature_split: Any = None,
    compute_dtype: Any = None,
    lengths: Optional[Sequence[int]] = None,
    slot_routing: Optional[Sequence[int]] = None,
    request_ids: Optional[Sequence[Any]] = None,
    slots: Optional[Sequence[int]] = None,
) -> Any:
    """One-shot aligned heterogeneous LoRA batch forward.

    Accepts either a stacked ``(B, T, D)`` tensor (uses
    :meth:`HeteroLoRABatchEngine.forward_packed`) or a sequence of per-request
    ``(T_i, D)`` arrays (uses :meth:`HeteroLoRABatchEngine.forward_arrays`).
    Returns outputs in logical request order.
    """
    engine = HeteroLoRABatchEngine(
        base_weight,
        feature_split=feature_split,
        compute_dtype=compute_dtype,
    )
    array = to_numpy(hidden_states)
    if array.ndim == 3:
        result = engine.forward_packed(
            hidden_states,
            adapters=adapters,
            scales=scales,
            lengths=lengths,
            slot_routing=slot_routing,
            request_ids=request_ids,
        )
        return result.outputs
    if array.ndim == 2 and not isinstance(hidden_states, (list, tuple)):
        raise ValueError(
            "a single 2-D tensor is one request; wrap it in a list or use "
            "HeteroLoRABatchEngine.forward with BatchRequest"
        )
    if isinstance(hidden_states, (list, tuple)) and len(hidden_states) > 0:
        return engine.forward_arrays(
            hidden_states,
            adapters=adapters,
            scales=scales,
            request_ids=request_ids,
            slots=slots,
            lengths=lengths,
        )
    raise TypeError(
        "hidden_states must be a (B, T, D) stacked tensor or a sequence of "
        f"(T_i, D) per-request arrays; got {type(hidden_states)!r}"
    )
