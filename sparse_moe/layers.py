"""Sparse expert dispatch, aggregation, and autograd integration."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from typing import Optional, Sequence, Tuple

import torch
import torch.nn.functional as F
from torch import Tensor, nn

from .routing import (
    RoutingPlan,
    TopKRouter,
    load_balance_loss,
    topk_gating,
    validate_token_ids,
)


__all__ = [
    "DispatchResult",
    "ExpertDispatch",
    "MLPExpert",
    "SparseMoE",
    "route_and_dispatch",
    "route_shards",
]


@dataclass
class DispatchResult:
    """Result of one shard's dispatch.

    ``output`` and the per-token routing tensors are restored to the shard's
    input order.  ``aux_loss`` is the global LoadBalance loss carried by the
    plan; ``local_aux_loss`` is included for diagnostics.  An empty shard still
    carries the global auxiliary loss, which makes replica aggregation
    unambiguous.
    """

    output: Tensor
    aux_loss: Tensor
    local_aux_loss: Tensor
    plan: RoutingPlan
    token_ids: Tensor
    selected_experts: Tensor
    accepted: Tensor
    weights: Tensor
    overflow_mask: Tensor

    @property
    def capacity(self) -> int:
        return self.plan.capacity

    @property
    def expert_indices(self) -> Tensor:
        """Alias for ``selected_experts``."""

        return self.selected_experts

    @property
    def overflow(self) -> Tensor:
        """Alias for ``overflow_mask``."""

        return self.overflow_mask


def _validate_hidden(hidden_states: Tensor, num_tokens: int) -> None:
    if hidden_states.dim() != 2:
        raise ValueError(
            "hidden_states must be a 2-D [tokens, hidden] tensor, "
            f"got {tuple(hidden_states.shape)}"
        )
    if hidden_states.shape[0] != num_tokens:
        raise ValueError("hidden_states and router scores must have the same token count")
    if not hidden_states.is_floating_point():
        raise TypeError("hidden_states must have a floating-point dtype")


def _normalize_experts(experts, num_experts: int):
    if experts is None:
        raise ValueError("experts cannot be None for a layer")
    if isinstance(experts, nn.ModuleList):
        module_list = experts
    elif isinstance(experts, (list, tuple)):
        if all(isinstance(expert, nn.Module) for expert in experts):
            module_list = nn.ModuleList(list(experts))
        elif all(callable(expert) for expert in experts):
            module_list = list(experts)
        else:
            raise TypeError("layer experts must be nn.Module or callable instances")
    else:
        raise TypeError("layer experts must be provided as a list of nn.Module instances")
    if len(module_list) != num_experts:
        raise ValueError("the number of expert modules does not match num_experts")
    return module_list


def _call_expert(experts, expert_id: int, tokens: Tensor) -> Tensor:
    if isinstance(experts, Tensor):
        if experts.dim() != 3 or experts.shape[0] <= expert_id:
            raise ValueError("expert weight tensor must have shape [num_experts, in, out]")
        return tokens.matmul(experts[expert_id])
    if isinstance(experts, (nn.ModuleList, list, tuple, Mapping)):
        output = experts[expert_id](tokens)
    elif callable(experts):
        output = experts(expert_id, tokens)
    else:
        raise TypeError("experts must be a sequence, a callable(expert_id, tokens), or a weight tensor")
    if not isinstance(output, Tensor):
        raise TypeError("an expert must return a Tensor")
    if output.dim() != 2 or output.shape[0] != tokens.shape[0]:
        raise ValueError("an expert must preserve the token dimension")
    return output


def _looks_like_experts(value) -> bool:
    if isinstance(value, (nn.Module, Tensor, Mapping)):
        return True
    if isinstance(value, (list, tuple)):
        return bool(value) and all(
            isinstance(item, nn.Module) or callable(item) for item in value
        )
    return callable(value)


def _restore_order(values: Tensor, permutation: Tensor) -> Tensor:
    inverse = torch.empty_like(permutation)
    inverse[permutation] = torch.arange(
        permutation.numel(), dtype=permutation.dtype, device=permutation.device
    )
    return values.index_select(0, inverse)


def _canonical_token_ids(
    token_ids,
    hidden_states: Tensor,
    plan: Optional[RoutingPlan],
) -> Tensor:
    num_tokens = int(hidden_states.shape[0])
    if token_ids is not None:
        return validate_token_ids(token_ids, num_tokens, hidden_states.device)
    if plan is not None:
        if plan.num_tokens != num_tokens:
            raise ValueError(
                "token_ids are required when a shard is smaller than its global routing plan"
            )
        # The common full-batch path supplies hidden states in the original
        # order used to build the plan.
        inverse = torch.argsort(plan.original_positions, stable=True)
        return plan.token_ids.index_select(0, inverse)
    return torch.arange(num_tokens, dtype=torch.long, device=hidden_states.device)


def _resolved_router(
    router: Optional[TopKRouter],
    num_experts: int,
    top_k: int,
    capacity_factor: float,
    capacity: Optional[int],
    score_mode: str,
    weight_mode: str,
) -> TopKRouter:
    if router is None:
        return TopKRouter(
            num_experts,
            top_k,
            capacity_factor=capacity_factor,
            capacity=capacity,
            score_mode=score_mode,
            weight_mode=weight_mode,
        )
    if router.num_experts != num_experts:
        raise ValueError("router.num_experts does not match the score matrix")
    return router


def route_and_dispatch(
    hidden_states: Tensor,
    router_scores: Optional[Tensor] = None,
    experts=None,
    *,
    plan: Optional[RoutingPlan] = None,
    token_ids=None,
    router: Optional[TopKRouter] = None,
    top_k: int = 2,
    capacity_factor: float = 1.25,
    capacity: Optional[int] = None,
    score_mode: str = "logits",
    weight_mode: str = "topk_softmax",
    overflow_mode: str = "passthrough",
    renormalize_dropped: bool = False,
    **kwargs,
) -> DispatchResult:
    """Route tokens, run experts, combine their outputs, and retain autograd.

    Overflow handling:
      * ``"passthrough"``: a token with no accepted route contributes its
        hidden state directly (capacity overflow bypass);
      * ``"drop"``: such a token contributes zero;
      * ``"residual"``: the hidden state is always added to routed outputs.

    The function sorts each shard by global token id before invoking experts.
    Expert implementations should therefore be token-wise (Linear, MLP, RMSNorm
    are fine; batch-coupled operators such as BatchNorm are not).
    """

    if router_scores is None:
        router_scores = kwargs.pop("router_logits", None)
    if kwargs:
        if experts is None:
            experts = kwargs.pop("expert_fn", None)
    if kwargs:
        raise TypeError(f"unexpected keyword arguments: {sorted(kwargs)}")
    if router_scores is None:
        raise ValueError("router_scores or router_logits is required")
    if experts is None:
        raise ValueError("experts is required")
    if not isinstance(router_scores, Tensor):
        router_scores = torch.as_tensor(
            router_scores,
            device=hidden_states.device,
            dtype=hidden_states.dtype,
        )
    if router_scores.dim() == 1:
        router_scores = router_scores.unsqueeze(0)
    _validate_hidden(hidden_states, int(router_scores.shape[0]))
    if router_scores.dim() != 2:
        raise ValueError("router_scores must be a 2-D [tokens, experts] tensor")
    if router_scores.shape[0] != hidden_states.shape[0]:
        raise ValueError("hidden_states and router_scores must have the same token count")
    num_tokens = int(hidden_states.shape[0])
    num_experts = int(router_scores.shape[1])
    if overflow_mode not in ("passthrough", "drop", "residual", "straight_through"):
        raise ValueError("overflow_mode must be 'passthrough', 'drop', or 'residual'")

    if plan is not None and router is None:
        top_k = plan.top_k
        score_mode = plan.score_mode
        weight_mode = plan.weight_mode
    effective_router = _resolved_router(
        router,
        num_experts,
        top_k,
        capacity_factor,
        capacity,
        score_mode,
        weight_mode,
    )
    if plan is None:
        plan = effective_router.plan(router_scores, token_ids=token_ids)
    else:
        if plan.num_experts != num_experts:
            raise ValueError("plan.num_experts does not match router_scores")
        if plan.top_k != effective_router.top_k:
            raise ValueError("plan.top_k does not match the router configuration")

    local_ids = _canonical_token_ids(token_ids, hidden_states, plan)
    if plan.num_tokens != local_ids.numel() and plan.num_tokens < local_ids.numel():
        raise ValueError("a shard cannot contain more tokens than the global plan")

    permutation = torch.argsort(local_ids, stable=True)
    sorted_ids = local_ids.index_select(0, permutation)
    sorted_hidden = hidden_states.index_select(0, permutation)
    sorted_scores = router_scores.index_select(0, permutation)

    selected_sorted, accepted_sorted = plan.for_shard(sorted_ids)
    gating = topk_gating(
        sorted_scores,
        plan.top_k,
        score_mode=effective_router.score_mode,
        weight_mode=effective_router.weight_mode,
    )
    if not torch.equal(gating.expert_indices, selected_sorted):
        raise ValueError("the supplied routing plan is inconsistent with the router scores")

    weights = gating.weights.to(dtype=sorted_hidden.dtype)
    if renormalize_dropped and num_tokens:
        weights = weights * accepted_sorted.to(dtype=weights.dtype)
        denominator = weights.sum(dim=-1, keepdim=True)
        safe = denominator > 0
        safe_denominator = torch.where(
            safe, denominator, torch.ones_like(denominator)
        )
        weights = torch.where(
            safe, weights / safe_denominator, torch.zeros_like(weights)
        )

    overflow_sorted = ~accepted_sorted.any(dim=-1)
    combined = torch.zeros_like(sorted_hidden)
    flat_experts = selected_sorted.reshape(-1)
    flat_accepted = accepted_sorted.reshape(-1)
    flat_weights = weights.reshape(-1)
    route_token_positions = torch.arange(
        num_tokens, device=hidden_states.device, dtype=torch.long
    ).repeat_interleave(plan.top_k)

    for expert_id in range(num_experts):
        active = (flat_experts == expert_id) & flat_accepted
        if not bool(active.any()):
            continue
        token_positions = route_token_positions[active]
        expert_tokens = sorted_hidden.index_select(0, token_positions)
        expert_output = _call_expert(experts, expert_id, expert_tokens)
        if expert_output.shape[1:] != sorted_hidden.shape[1:]:
            raise ValueError("expert output width must equal the hidden width")
        contribution = (expert_output * flat_weights[active].unsqueeze(-1)).to(
            dtype=sorted_hidden.dtype
        )
        combined = combined.index_add(0, token_positions, contribution)

    if overflow_mode in ("passthrough", "straight_through"):
        combined = combined + sorted_hidden * overflow_sorted.unsqueeze(-1).to(
            dtype=sorted_hidden.dtype
        )
    elif overflow_mode == "residual":
        combined = combined + sorted_hidden

    output = _restore_order(combined, permutation)
    selected = _restore_order(selected_sorted, permutation)
    accepted = _restore_order(accepted_sorted, permutation)
    restored_weights = _restore_order(weights, permutation)
    overflow_mask = _restore_order(overflow_sorted, permutation)

    local_aux = load_balance_loss(
        gating.gate_probs,
        gating.expert_indices,
        num_experts=num_experts,
    )
    if plan.gate_probs is None:
        global_aux = local_aux
    else:
        global_aux = plan.compute_aux_loss()

    return DispatchResult(
        output=output,
        aux_loss=global_aux,
        local_aux_loss=local_aux,
        plan=plan,
        token_ids=local_ids,
        selected_experts=selected,
        accepted=accepted,
        weights=restored_weights,
        overflow_mask=overflow_mask,
    )


def route_shards(
    hidden_shards: Sequence[Tensor],
    router_score_shards: Sequence[Tensor],
    token_id_shards: Optional[Sequence[Tensor]] = None,
    experts=None,
    *,
    router: Optional[TopKRouter] = None,
    top_k: int = 2,
    capacity_factor: float = 1.25,
    capacity: Optional[int] = None,
    score_mode: str = "logits",
    weight_mode: str = "topk_softmax",
    overflow_mode: str = "passthrough",
    renormalize_dropped: bool = False,
    plan: Optional[RoutingPlan] = None,
) -> Tuple[list[DispatchResult], RoutingPlan]:
    """Route several replicas against one global capacity plan.

    The routing plan is constructed once from the concatenated global scores.
    Every replica then applies the same immutable plan.  Supply ``plan`` when
    the global scores are materialized elsewhere.
    """

    if experts is None and token_id_shards is not None and _looks_like_experts(token_id_shards):
        experts = token_id_shards
        token_id_shards = None
    if experts is None:
        raise ValueError("experts is required")
    if token_id_shards is None:
        token_id_shards = []
        offset = 0
        for hidden in hidden_shards:
            shard_size = int(hidden.shape[0])
            token_id_shards.append(
                torch.arange(offset, offset + shard_size, device=hidden.device, dtype=torch.long)
            )
            offset += shard_size

    if len(hidden_shards) != len(router_score_shards) or len(hidden_shards) != len(token_id_shards):
        raise ValueError("hidden, router-score, and token-id shard lists must have equal length")
    if not hidden_shards:
        raise ValueError("at least one shard is required")

    if plan is None:
        global_scores = torch.cat(list(router_score_shards), dim=0)
        global_ids = torch.cat(
            [
                torch.as_tensor(ids, device=global_scores.device, dtype=torch.long).reshape(-1)
                for ids in token_id_shards
            ],
            dim=0,
        )
        effective_router = _resolved_router(
            router,
            int(global_scores.shape[1]),
            top_k,
            capacity_factor,
            capacity,
            score_mode,
            weight_mode,
        )
        plan = effective_router.plan(global_scores, token_ids=global_ids)
    else:
        resolved_score_mode = (
            plan.score_mode if router is None else score_mode
        )
        resolved_weight_mode = (
            plan.weight_mode if router is None else weight_mode
        )
        effective_router = _resolved_router(
            router,
            plan.num_experts,
            plan.top_k,
            capacity_factor,
            capacity,
            resolved_score_mode,
            resolved_weight_mode,
        )

    def shard_order(index: int) -> Tuple[float, int]:
        ids = torch.as_tensor(token_id_shards[index])
        if ids.numel() == 0:
            return float("inf"), index
        return float(int(ids.min().item())), index

    results: list[Optional[DispatchResult]] = [None] * len(hidden_shards)
    # Processing replicas in canonical token-id order gives expert parameter
    # gradients the same accumulation order for contiguous, non-overlapping
    # splits.  The returned list still follows the caller's shard order.
    for index in sorted(range(len(hidden_shards)), key=shard_order):
        results[index] = route_and_dispatch(
            hidden_shards[index],
            router_score_shards[index],
            experts,
            plan=plan,
            token_ids=token_id_shards[index],
            router=effective_router,
            overflow_mode=overflow_mode,
            renormalize_dropped=renormalize_dropped,
        )
    return results, plan


class MLPExpert(nn.Module):
    """A token-wise two-layer expert used by the default ``SparseMoE``."""

    def __init__(self, input_dim: int, hidden_dim: Optional[int] = None) -> None:
        super().__init__()
        hidden_dim = int(hidden_dim or input_dim * 4)
        self.fc1 = nn.Linear(input_dim, hidden_dim)
        self.fc2 = nn.Linear(hidden_dim, input_dim)

    def forward(self, hidden_states: Tensor) -> Tensor:
        return self.fc2(F.gelu(self.fc1(hidden_states)))


class ExpertDispatch(nn.Module):
    """A reusable dispatch/combine module over a fixed expert list."""

    def __init__(
        self,
        num_experts: int,
        experts,
        *,
        top_k: int = 2,
        capacity_factor: float = 1.25,
        capacity: Optional[int] = None,
        score_mode: str = "logits",
        weight_mode: str = "topk_softmax",
        overflow_mode: str = "passthrough",
        renormalize_dropped: bool = False,
        router: Optional[TopKRouter] = None,
    ) -> None:
        super().__init__()
        self.num_experts = int(num_experts)
        self.experts = _normalize_experts(experts, self.num_experts)
        self.router = router or TopKRouter(
            self.num_experts,
            top_k,
            capacity_factor=capacity_factor,
            capacity=capacity,
            score_mode=score_mode,
            weight_mode=weight_mode,
        )
        if self.router.num_experts != self.num_experts:
            raise ValueError("router.num_experts does not match num_experts")
        self.overflow_mode = overflow_mode
        self.renormalize_dropped = renormalize_dropped
        self.last_result: Optional[DispatchResult] = None

    @property
    def top_k(self) -> int:
        return self.router.top_k

    @property
    def capacity_factor(self) -> float:
        return self.router.capacity_factor

    @property
    def capacity(self) -> Optional[int]:
        return self.router.capacity

    def forward_with_details(
        self,
        hidden_states: Tensor,
        router_scores: Optional[Tensor] = None,
        token_ids=None,
        *,
        plan: Optional[RoutingPlan] = None,
        **kwargs,
    ) -> DispatchResult:
        if router_scores is None:
            router_scores = kwargs.pop("router_logits", None)
        if kwargs:
            raise TypeError(f"unexpected keyword arguments: {sorted(kwargs)}")
        if router_scores is None:
            raise ValueError("router_scores or router_logits is required")
        result = route_and_dispatch(
            hidden_states,
            router_scores,
            self.experts,
            plan=plan,
            token_ids=token_ids,
            router=self.router,
            overflow_mode=self.overflow_mode,
            renormalize_dropped=self.renormalize_dropped,
        )
        self.last_result = result
        return result

    def forward(
        self,
        hidden_states: Tensor,
        router_scores: Optional[Tensor] = None,
        token_ids=None,
        *,
        plan: Optional[RoutingPlan] = None,
        **kwargs,
    ) -> Tuple[Tensor, Tensor]:
        result = self.forward_with_details(
            hidden_states,
            router_scores,
            token_ids=token_ids,
            plan=plan,
            **kwargs,
        )
        return result.output, result.aux_loss


class SparseMoE(ExpertDispatch):
    """Sparse MoE layer with a trainable router and token-wise experts."""

    def __init__(
        self,
        num_experts: int,
        input_dim: Optional[int] = None,
        hidden_dim: Optional[int] = None,
        *,
        experts=None,
        top_k: int = 2,
        capacity_factor: float = 1.25,
        capacity: Optional[int] = None,
        score_mode: str = "logits",
        weight_mode: str = "topk_softmax",
        overflow_mode: str = "passthrough",
        renormalize_dropped: bool = False,
        router: Optional[TopKRouter] = None,
    ) -> None:
        if num_experts <= 0:
            raise ValueError("num_experts must be positive")
        if experts is None:
            if input_dim is None:
                raise ValueError("input_dim is required when experts are not supplied")
            expert_list = [MLPExpert(input_dim, hidden_dim) for _ in range(num_experts)]
        else:
            expert_list = experts
            if input_dim is None and isinstance(experts, (list, tuple, nn.ModuleList)) and len(experts):
                first = experts[0]
                if isinstance(first, nn.Linear):
                    input_dim = first.in_features
                elif isinstance(first, MLPExpert):
                    input_dim = first.fc1.in_features
        if input_dim is None:
            raise ValueError("input_dim could not be inferred from experts")

        super().__init__(
            num_experts,
            expert_list,
            top_k=top_k,
            capacity_factor=capacity_factor,
            capacity=capacity,
            score_mode=score_mode,
            weight_mode=weight_mode,
            overflow_mode=overflow_mode,
            renormalize_dropped=renormalize_dropped,
            router=router,
        )
        self.input_dim = int(input_dim)
        self.hidden_dim = hidden_dim
        self.gate = nn.Linear(self.input_dim, num_experts, bias=False)

    def forward(
        self,
        hidden_states: Tensor,
        router_scores: Optional[Tensor] = None,
        token_ids=None,
        *,
        plan: Optional[RoutingPlan] = None,
        **kwargs,
    ) -> Tuple[Tensor, Tensor]:
        if router_scores is None:
            router_scores = kwargs.pop("router_logits", None)
        if kwargs:
            raise TypeError(f"unexpected keyword arguments: {sorted(kwargs)}")
        if router_scores is None:
            if hidden_states.shape[-1] != self.input_dim:
                raise ValueError("hidden width does not match input_dim")
            router_scores = self.gate(hidden_states)
        return super().forward(
            hidden_states,
            router_scores,
            token_ids=token_ids,
            plan=plan,
        )

    def forward_with_details(
        self,
        hidden_states: Tensor,
        router_scores: Optional[Tensor] = None,
        token_ids=None,
        *,
        plan: Optional[RoutingPlan] = None,
        **kwargs,
    ) -> DispatchResult:
        if router_scores is None:
            router_scores = kwargs.pop("router_logits", None)
        if kwargs:
            raise TypeError(f"unexpected keyword arguments: {sorted(kwargs)}")
        if router_scores is None:
            if hidden_states.shape[-1] != self.input_dim:
                raise ValueError("hidden width does not match input_dim")
            router_scores = self.gate(hidden_states)
        return super().forward_with_details(
            hidden_states,
            router_scores,
            token_ids=token_ids,
            plan=plan,
        )
