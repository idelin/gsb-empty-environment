"""Slot routing, out-of-order permutation handling and rank grouping."""

from __future__ import annotations

from typing import Any, Optional, Sequence, Tuple

import numpy as np

from .types import (
    BatchRequest,
    RankGroupPlan,
    RouteEntry,
    RoutingPlan,
)


def resolve_feature_partition(
    in_features: int,
    feature_split: Any = None,
    shard_widths: Optional[Sequence[int]] = None,
) -> Tuple[Tuple[int, int], ...]:
    """Resolve contiguous feature-dimension shard boundaries.

    ``feature_split`` may be:

    * ``None`` -- a single full-width shard ``((0, in_features),)``;
    * an ``int`` -- split into that many (near) equal contiguous shards,
      matching ``np.array_split`` semantics;
    * a sequence of ints -- explicit shard widths summing to
      ``in_features``;
    * a sequence of ``(start, stop)`` boundary pairs -- used verbatim.

    ``shard_widths`` (from explicitly supplied ``feature_shards``) takes
    precedence when ``feature_split`` is ``None``.
    """
    if feature_split is not None:
        if isinstance(feature_split, (tuple, list)) and feature_split and isinstance(
            feature_split[0], (tuple, list)
        ):
            boundaries = tuple((int(a), int(b)) for a, b in feature_split)
            if boundaries[0][0] != 0 or boundaries[-1][1] != in_features:
                raise ValueError(
                    "feature_split boundaries must cover [0, in_features), "
                    f"got {boundaries} for in_features={in_features}"
                )
            for (_, prev_stop), (start, _) in zip(boundaries, boundaries[1:]):
                if prev_stop != start:
                    raise ValueError(f"feature_split boundaries must be contiguous: {boundaries}")
            return boundaries
        if isinstance(feature_split, (int, np.integer)):
            count = int(feature_split)
            if count <= 0:
                raise ValueError(f"feature_split count must be positive, got {feature_split}")
            widths = np.array_split(np.arange(in_features), count)
            boundaries = []
            cursor = 0
            for piece in widths:
                width = int(piece.size)
                boundaries.append((cursor, cursor + width))
                cursor += width
            return tuple(boundaries)
        if isinstance(feature_split, (tuple, list)):
            widths = [int(w) for w in feature_split]
            if sum(widths) != in_features:
                raise ValueError(
                    f"feature_split widths {widths} sum to {sum(widths)} != in_features {in_features}"
                )
            boundaries = []
            cursor = 0
            for width in widths:
                boundaries.append((cursor, cursor + width))
                cursor += width
            return tuple(boundaries)
        raise TypeError(f"unsupported feature_split spec: {feature_split!r}")

    if shard_widths is not None:
        widths = [int(w) for w in shard_widths]
        if sum(widths) != in_features:
            raise ValueError(
                f"feature shard widths {widths} sum to {sum(widths)} != in_features {in_features}"
            )
        boundaries = []
        cursor = 0
        for width in widths:
            boundaries.append((cursor, cursor + width))
            cursor += width
        return tuple(boundaries)

    return ((0, int(in_features)),)


def _request_token_length(request: BatchRequest) -> int:
    hidden = np.asarray(request.hidden_states)
    if hidden.ndim != 2:
        raise ValueError(
            "BatchRequest.hidden_states must be a 2-D (tokens, features) tensor, "
            f"got shape {hidden.shape}"
        )
    total_tokens = int(hidden.shape[0])
    if request.length is None:
        return total_tokens
    length = int(request.length)
    if not 0 <= length <= total_tokens:
        raise ValueError(
            f"request {request.request_id!r}: length {length} out of range for "
            f"{total_tokens} token rows"
        )
    return length


def build_routing(
    requests: Sequence[BatchRequest],
    feature_split: Any = None,
    in_features: Optional[int] = None,
    out_features: Optional[int] = None,
) -> RoutingPlan:
    """Build the slot routing table and exact-rank group plan.

    The request sequence is the logical/arrival order (index = request ordinal).
    Each request's optional ``slot`` places it in the packed compute buffer;
    omitted slots default to the request ordinal.  Slot values must be unique
    and cover ``0..n-1``.
    """
    n_requests = len(requests)
    if n_requests == 0:
        raise ValueError("a batch must contain at least one request")

    slot_of_request = []
    seen_slots = {}
    for index, request in enumerate(requests):
        slot = index if request.slot is None else request.slot
        if not 0 <= slot < n_requests:
            raise ValueError(
                f"request index {index} ({request.request_id!r}) declares slot {slot} "
                f"outside [0, {n_requests - 1}]"
            )
        if slot in seen_slots:
            raise ValueError(
                f"slot {slot} is claimed by request index {seen_slots[slot]} and "
                f"request index {index} ({request.request_id!r}); slots must be unique"
            )
        seen_slots[slot] = index
        slot_of_request.append(slot)

    slot_to_request = [0] * n_requests
    for request_index, slot in enumerate(slot_of_request):
        slot_to_request[slot] = request_index
    slot_to_request_tuple = tuple(slot_to_request)

    lengths_by_request = [_request_token_length(request) for request in requests]
    total_tokens = sum(lengths_by_request)

    if in_features is None:
        first = np.asarray(requests[0].hidden_states)
        in_features = int(first.shape[1])
    if out_features is None:
        out_features = 0

    shard_widths = None
    if requests[0].feature_shards is not None:
        shard_widths = [int(np.asarray(shard).shape[1]) for shard in requests[0].feature_shards]
    partition = resolve_feature_partition(in_features, feature_split, shard_widths)

    routes = []
    for index, request in enumerate(requests):
        adapter = request.adapter
        if adapter is None or adapter.is_passthrough:
            adapter_key = None
            adapter_id = None
            rank = 0
            passthrough = True
            scale = 0.0 if adapter is None else adapter.scale
        else:
            adapter_key = adapter.key
            adapter_id = adapter.adapter_id
            rank = adapter.rank
            passthrough = False
            scale = request.effective_scale()
        routes.append(
            RouteEntry(
                request_index=index,
                request_id=request.request_id,
                slot=slot_of_request[index],
                length=lengths_by_request[index],
                adapter_key=adapter_key,
                adapter_id=adapter_id,
                rank=rank,
                scale=scale,
                passthrough=passthrough,
            )
        )

    # Group slots by adapter identity.  Iterate slots in packed (slot) order so
    # group packing is deterministic; groups are ordered by first slot sighting.
    groups_by_key: dict = {}
    group_order = []
    for slot in range(n_requests):
        request_index = slot_to_request[slot]
        route = routes[request_index]
        if route.passthrough:
            continue
        if route.adapter_key not in groups_by_key:
            groups_by_key[route.adapter_key] = {
                "adapter_id": route.adapter_id,
                "rank": route.rank,
                "slots": [],
                "request_indices": [],
                "lengths": [],
            }
            group_order.append(route.adapter_key)
        group = groups_by_key[route.adapter_key]
        group["slots"].append(slot)
        group["request_indices"].append(request_index)
        group["lengths"].append(route.length)

    group_plans = []
    for key in group_order:
        group = groups_by_key[key]
        slots = tuple(group["slots"])
        lengths = tuple(group["lengths"])
        packed_tokens = int(sum(lengths))
        rank = int(group["rank"])
        group_plans.append(
            RankGroupPlan(
                adapter_key=key,
                adapter_id=group["adapter_id"],
                rank=rank,
                slots=slots,
                request_indices=tuple(group["request_indices"]),
                token_lengths=lengths,
                packed_tokens=packed_tokens,
                packed_h_shape=(packed_tokens, rank),
                packed_delta_shape=(packed_tokens, int(out_features)),
            )
        )

    return RoutingPlan(
        num_requests=n_requests,
        num_slots=n_requests,
        slot_to_request=slot_to_request_tuple,
        routes=tuple(routes),
        groups=tuple(group_plans),
        total_tokens=int(total_tokens),
        feature_partition=partition,
    )
