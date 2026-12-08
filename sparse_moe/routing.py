"""Deterministic sparse routing primitives for CPU PyTorch.

The routing plan in this module is deliberately separated from the expert
computation.  A plan is built from the *global* router scores and the global
token identifiers.  Consequently, splitting a batch, reordering samples, or
running an empty replica cannot move a token across an expert capacity
boundary.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Optional, Tuple

import torch
import torch.nn.functional as F
from torch import Tensor


__all__ = [
    "GatingResult",
    "LoadBalanceStats",
    "RoutingPlan",
    "TopKRouter",
    "SparseRouter",
    "aux_loss",
    "build_routing_plan",
    "combine_shard_outputs",
    "compute_capacity",
    "compute_aux_loss",
    "load_balance_loss",
    "load_balancing_loss",
    "load_balance_stats",
    "topk_gating",
    "validate_token_ids",
]


def _as_score_matrix(scores: Tensor) -> Tensor:
    if not isinstance(scores, Tensor):
        scores = torch.as_tensor(scores)
    if scores.dim() == 1:
        scores = scores.unsqueeze(0)
    if scores.dim() != 2:
        raise ValueError(f"router scores must be a 2-D [tokens, experts] tensor, got {tuple(scores.shape)}")
    if scores.shape[1] == 0:
        raise ValueError("a router must expose at least one expert")
    if not scores.is_floating_point():
        raise TypeError("router scores must have a floating-point dtype")
    if not bool(torch.isfinite(scores.detach()).all()):
        raise ValueError("router scores must be finite")
    return scores


def validate_token_ids(token_ids, num_tokens: int, device: torch.device, dtype: torch.dtype = torch.long) -> Tensor:
    """Return a validated 1-D, globally unique token identifier tensor."""

    if token_ids is None:
        return torch.arange(num_tokens, device=device, dtype=dtype)
    if not isinstance(token_ids, Tensor):
        token_ids = torch.as_tensor(token_ids, device=device)
    token_ids = token_ids.to(device=device)
    if token_ids.dim() != 1 or token_ids.numel() != num_tokens:
        raise ValueError(
            f"token_ids must have shape [{num_tokens}], got {tuple(token_ids.shape)}"
        )
    if num_tokens == 0:
        return torch.empty(0, device=device, dtype=dtype)
    if token_ids.dtype not in (
        torch.int8,
        torch.int16,
        torch.int32,
        torch.int64,
        torch.uint8,
    ):
        raise TypeError("token_ids must be integers")
    token_ids = token_ids.to(dtype=dtype)
    if num_tokens > 1:
        sorted_ids = torch.sort(token_ids, stable=True).values
        if not torch.equal(sorted_ids[1:], sorted_ids[:-1]):
            raise ValueError("token_ids must be globally unique")
    return token_ids


def compute_capacity(
    num_tokens: int,
    num_experts: int,
    top_k: int = 1,
    capacity_factor: float = 1.0,
    capacity: Optional[int] = None,
) -> int:
    """Compute the per-expert route capacity.

    By default the capacity is the smallest integer covering

        capacity_factor * num_tokens * top_k / num_experts

    route slots.  ``capacity_factor`` therefore has the usual MoE meaning and
    is independent of how the token stream is replicated.  An explicit
    ``capacity`` override is accepted for engines that expose a fixed
    capacity.
    """

    if num_experts <= 0:
        raise ValueError("num_experts must be positive")
    if top_k <= 0:
        raise ValueError("top_k must be positive")
    if num_tokens < 0:
        raise ValueError("num_tokens must be non-negative")
    if capacity is not None:
        capacity = int(capacity)
        if capacity < 0:
            raise ValueError("capacity must be non-negative")
        return capacity
    if capacity_factor < 0:
        raise ValueError("capacity_factor must be non-negative")
    if num_tokens == 0 or capacity_factor == 0:
        return 0
    return int(math.ceil(float(capacity_factor) * num_tokens * top_k / num_experts))


def _tokenwise_topk(scores: Tensor, top_k: int) -> Tensor:
    """Top-k with a stable, order-independent tie break.

    Stable descending sort keeps the lower expert index first whenever two
    logits are equal.  This is important because ``torch.topk`` does not
    specify tie order on all CPU backends.
    """

    if top_k <= 0 or top_k > scores.shape[1]:
        raise ValueError(f"top_k must be in [1, {scores.shape[1]}], got {top_k}")
    _, indices = torch.sort(scores.detach(), dim=-1, descending=True, stable=True)
    return indices[:, :top_k]


def _safe_normalize(values: Tensor) -> Tensor:
    denominator = values.sum(dim=-1, keepdim=True)
    safe_denominator = torch.where(
        denominator > 0, denominator, torch.ones_like(denominator)
    )
    normalized = values / safe_denominator
    uniform = torch.full_like(values, 1.0 / values.shape[-1])
    return torch.where(denominator > 0, normalized, uniform)


@dataclass
class GatingResult:
    """Differentiable gate weights plus the integer routing decision."""

    weights: Tensor
    expert_indices: Tensor
    gate_probs: Tensor


def topk_gating(
    scores: Tensor,
    top_k: int,
    *,
    score_mode: str = "logits",
    weight_mode: str = "topk_softmax",
) -> GatingResult:
    """Select top-k experts and compute differentiable gate weights.

    ``score_mode="logits"`` interprets the input as router logits and computes
    full-softmax probabilities for the auxiliary loss.  ``score_mode="probs"``
    interprets the input as already-normalized expert probabilities.

    ``weight_mode`` controls the weights used for expert outputs:
      * ``"topk_softmax"``: softmax over the selected experts;
      * ``"softmax"``: probabilities from the full expert softmax;
      * ``"sigmoid"``: normalized sigmoid scores over the selected experts;
      * ``"none"``: selected scores are used unchanged.
    """

    scores = _as_score_matrix(scores)
    if score_mode not in ("logits", "probs"):
        raise ValueError("score_mode must be 'logits' or 'probs'")
    if weight_mode not in ("topk_softmax", "softmax", "sigmoid", "none"):
        raise ValueError("weight_mode must be 'topk_softmax', 'softmax', 'sigmoid', or 'none'")

    expert_indices = _tokenwise_topk(scores, top_k)
    selected_scores = torch.gather(scores, dim=-1, index=expert_indices)

    if score_mode == "logits":
        gate_probs = F.softmax(scores, dim=-1)
    else:
        gate_probs = _safe_normalize(scores)

    if weight_mode == "topk_softmax":
        if score_mode == "logits":
            weights = F.softmax(selected_scores, dim=-1)
        else:
            weights = _safe_normalize(selected_scores)
    elif weight_mode == "softmax":
        weights = torch.gather(gate_probs, dim=-1, index=expert_indices)
    elif weight_mode == "sigmoid":
        if score_mode == "logits":
            weights = _safe_normalize(torch.sigmoid(selected_scores))
        else:
            weights = _safe_normalize(selected_scores)
    else:
        weights = selected_scores

    return GatingResult(weights=weights, expert_indices=expert_indices, gate_probs=gate_probs)


def _capacity_select(priority: Tensor, token_ids: Tensor, capacity: int) -> Tensor:
    """Select at most ``capacity`` candidates.

    Candidates are ordered by descending priority and then ascending global
    token id.  The cutoff value is found with ``topk``; only candidates whose
    exact score equals the cutoff need the token-id tie break.  This keeps the
    common path linear in the number of candidate routes and gives a stable
    result in the fully-tied case.
    """

    num_candidates = priority.numel()
    if capacity <= 0 or num_candidates == 0:
        return torch.zeros(num_candidates, dtype=torch.bool, device=priority.device)
    if num_candidates <= capacity:
        return torch.ones(num_candidates, dtype=torch.bool, device=priority.device)

    cutoff = torch.topk(priority.detach(), capacity, largest=True, sorted=False).values.min()
    accepted = priority > cutoff
    remaining = capacity - int(accepted.sum().item())
    if remaining > 0:
        tied = priority == cutoff
        tied_positions = torch.nonzero(tied, as_tuple=False).squeeze(1)
        tie_order = torch.argsort(token_ids[tied_positions], stable=True)
        accepted[tied_positions[tie_order[:remaining]]] = True
    return accepted


def load_balance_stats(
    gate_probs: Tensor,
    expert_indices: Tensor,
    num_experts: Optional[int] = None,
) -> "LoadBalanceStats":
    """Collect replica-safe LoadBalance statistics.

    The counts are detached while the sum of gate probabilities remains
    differentiable.  An empty shard contributes a zero numerator and zero
    denominator, so merging shards is exact and never produces ``NaN``.
    """

    gate_probs = _as_score_matrix(gate_probs)
    if not isinstance(expert_indices, Tensor):
        expert_indices = torch.as_tensor(expert_indices, device=gate_probs.device)
    if expert_indices.dim() == 1:
        expert_indices = expert_indices.unsqueeze(-1)
    if expert_indices.dim() != 2:
        raise ValueError("expert_indices must be a 2-D [tokens, top_k] tensor")
    if expert_indices.shape[0] != gate_probs.shape[0]:
        raise ValueError("expert_indices and gate_probs must have the same number of tokens")
    if num_experts is None:
        num_experts = gate_probs.shape[1]
    if num_experts != gate_probs.shape[1]:
        raise ValueError("num_experts does not match gate_probs")
    expert_indices = expert_indices.to(device=gate_probs.device, dtype=torch.long)
    if expert_indices.numel() and (
        int(expert_indices.min().item()) < 0 or int(expert_indices.max().item()) >= num_experts
    ):
        raise ValueError("expert_indices contains an out-of-range expert id")

    counts = torch.bincount(
        expert_indices.detach().reshape(-1),
        minlength=num_experts,
    )[:num_experts].to(dtype=gate_probs.dtype, device=gate_probs.device)
    return LoadBalanceStats(
        num_tokens=int(gate_probs.shape[0]),
        num_routes=int(expert_indices.numel()),
        sum_gate_probs=gate_probs.sum(dim=0),
        counts=counts,
    )


@dataclass
class LoadBalanceStats:
    """Additive LoadBalance statistics suitable for replica merging."""

    num_tokens: int
    num_routes: int
    sum_gate_probs: Tensor
    counts: Tensor

    def merge(self, other: "LoadBalanceStats") -> "LoadBalanceStats":
        if self.sum_gate_probs.shape != other.sum_gate_probs.shape:
            raise ValueError("cannot merge LoadBalanceStats with different expert counts")
        return LoadBalanceStats(
            num_tokens=self.num_tokens + other.num_tokens,
            num_routes=self.num_routes + other.num_routes,
            sum_gate_probs=self.sum_gate_probs + other.sum_gate_probs,
            counts=self.counts + other.counts,
        )

    def loss(self) -> Tensor:
        """Return ``num_experts * sum_e(f_e * p_e)``.

        Missing tokens/routes produce a differentiable zero, which makes
        empty replicas well-defined.
        """

        num_experts = int(self.sum_gate_probs.numel())
        if self.num_tokens == 0 or self.num_routes == 0:
            return self.sum_gate_probs.sum() * 0.0
        mean_probs = self.sum_gate_probs / float(self.num_tokens)
        route_fraction = self.counts / float(self.num_routes)
        return num_experts * torch.sum(mean_probs * route_fraction)


def load_balance_loss(
    gate_probs: Tensor,
    expert_indices: Tensor,
    num_experts: Optional[int] = None,
    *,
    score_mode: str = "auto",
) -> Tensor:
    """Standard differentiable load-balancing auxiliary loss.

    The expert allocation fraction is detached, while ``gate_probs`` keeps its
    gradient.  ``expert_indices`` must contain the pre-capacity top-k routing
    decisions; capacity-dropped routes still contribute to the balancing
    statistic in the usual formulation.  ``score_mode="auto"`` treats rows
    that already sum to one as probabilities and softmaxes raw logits;
    ``"probs"`` and ``"logits"`` force either interpretation.
    """

    if score_mode not in ("auto", "probs", "logits"):
        raise ValueError("score_mode must be 'auto', 'probs', or 'logits'")
    gate_probs = _as_score_matrix(gate_probs)
    if score_mode == "logits":
        gate_probs = F.softmax(gate_probs, dim=-1)
    elif score_mode == "auto" and gate_probs.shape[0] and not bool(
        torch.allclose(
            gate_probs.detach().sum(dim=-1),
            torch.ones(gate_probs.shape[0], dtype=gate_probs.dtype, device=gate_probs.device),
            rtol=1e-5,
            atol=1e-2
            if gate_probs.dtype in (torch.float16, torch.bfloat16)
            else 1e-5,
        )
    ):
        gate_probs = F.softmax(gate_probs, dim=-1)
    return load_balance_stats(gate_probs, expert_indices, num_experts=num_experts).loss()


def aux_loss(
    router_scores: Tensor,
    expert_indices: Optional[Tensor] = None,
    *,
    top_k: Optional[int] = None,
    score_mode: str = "auto",
    weight_mode: str = "topk_softmax",
    num_experts: Optional[int] = None,
) -> Tensor:
    """Convenience LoadBalance loss from router logits/scores.

    When ``expert_indices`` is omitted, deterministic TopK assignments are
    computed first.  Pass precomputed pre-capacity indices to make the loss
    reflect an existing global routing plan.
    """

    score_matrix = _as_score_matrix(router_scores)
    if expert_indices is not None and not isinstance(expert_indices, Tensor):
        expert_indices = torch.as_tensor(expert_indices, device=score_matrix.device)
    if score_mode not in ("auto", "probs", "logits"):
        raise ValueError("score_mode must be 'auto', 'probs', or 'logits'")
    if score_mode == "auto":
        if score_matrix.shape[0] and not bool(
            torch.allclose(
                score_matrix.detach().sum(dim=-1),
                torch.ones(
                    score_matrix.shape[0],
                    dtype=score_matrix.dtype,
                    device=score_matrix.device,
                ),
                rtol=1e-5,
                atol=1e-2
                if score_matrix.dtype in (torch.float16, torch.bfloat16)
                else 1e-5,
            )
        ):
            score_mode = "logits"
        else:
            score_mode = "probs"
    if top_k is None:
        if expert_indices is None:
            top_k = min(2, score_matrix.shape[1])
        elif expert_indices.dim() <= 1:
            top_k = 1
        else:
            top_k = int(expert_indices.shape[-1])
    gating = topk_gating(
        score_matrix,
        top_k,
        score_mode=score_mode,
        weight_mode=weight_mode,
    )
    if expert_indices is None:
        expert_indices = gating.expert_indices
    return load_balance_loss(
        gating.gate_probs,
        expert_indices,
        num_experts=num_experts,
    )


compute_aux_loss = aux_loss
load_balancing_loss = load_balance_loss


@dataclass
class RoutingPlan:
    """Global, deterministic routing and capacity assignment.

    All tensor fields are in canonical token-id order.  ``accepted`` describes
    whether a route survives the global capacity cutoff.  The plan can be
    applied to any shard by mapping the shard's global token ids into
    ``token_ids``.
    """

    num_tokens: int
    num_experts: int
    top_k: int
    capacity: int
    capacity_factor: float
    token_ids: Tensor
    original_positions: Tensor
    selected_experts: Tensor
    accepted: Tensor
    gate_probs: Optional[Tensor] = None
    score_mode: str = "logits"
    weight_mode: str = "topk_softmax"

    def __post_init__(self) -> None:
        expected = (self.num_tokens, self.top_k)
        if tuple(self.selected_experts.shape) != expected:
            raise ValueError("selected_experts has an inconsistent shape")
        if tuple(self.accepted.shape) != expected:
            raise ValueError("accepted has an inconsistent shape")
        if self.gate_probs is not None and tuple(self.gate_probs.shape) != (
            self.num_tokens,
            self.num_experts,
        ):
            raise ValueError("gate_probs has an inconsistent shape")

    @property
    def accepted_counts(self) -> Tensor:
        flat = self.selected_experts[self.accepted]
        return torch.bincount(flat, minlength=self.num_experts)

    @property
    def expert_indices(self) -> Tensor:
        """Alias for ``selected_experts``."""

        return self.selected_experts

    @property
    def dropped_mask(self) -> Tensor:
        return ~self.accepted.any(dim=-1)

    def compute_aux_loss(self) -> Optional[Tensor]:
        """Return the global LoadBalance loss for this plan."""

        if self.gate_probs is None:
            return None
        return load_balance_loss(
            self.gate_probs,
            self.selected_experts,
            num_experts=self.num_experts,
        )

    @property
    def aux_loss(self) -> Optional[Tensor]:
        return self.compute_aux_loss()

    @property
    def accepted_any(self) -> Tensor:
        return self.accepted.any(dim=-1)

    def map_token_ids(self, token_ids: Tensor) -> Tensor:
        """Map shard token ids to canonical plan rows."""

        if not isinstance(token_ids, Tensor):
            token_ids = torch.as_tensor(
                token_ids,
                dtype=torch.long,
                device=self.token_ids.device,
            )
        if token_ids.dtype != torch.long:
            token_ids = token_ids.to(dtype=torch.long, device=self.token_ids.device)
        if self.num_tokens == 0:
            if token_ids.numel() != 0:
                raise ValueError("non-empty shard cannot be mapped into an empty plan")
            return torch.empty(0, dtype=torch.long, device=token_ids.device)
        positions = torch.searchsorted(self.token_ids, token_ids)
        clamped = positions.clamp(max=self.num_tokens - 1)
        if not torch.equal(self.token_ids.index_select(0, clamped), token_ids):
            raise ValueError("a shard token id is not present in the global routing plan")
        return positions

    def for_shard(self, token_ids: Tensor) -> Tuple[Tensor, Tensor]:
        """Return ``(selected_experts, accepted)`` for a shard."""

        positions = self.map_token_ids(token_ids)
        return (
            self.selected_experts.index_select(0, positions),
            self.accepted.index_select(0, positions),
        )


def build_routing_plan(
    router_scores: Optional[Tensor] = None,
    *,
    router_logits: Optional[Tensor] = None,
    top_k: int = 2,
    capacity_factor: float = 1.25,
    capacity: Optional[int] = None,
    token_ids=None,
    global_num_tokens: Optional[int] = None,
    score_mode: str = "logits",
    weight_mode: str = "topk_softmax",
) -> RoutingPlan:
    """Build a global deterministic routing plan.

    ``global_num_tokens`` lets a caller construct a local plan while using the
    global capacity denominator.  For true arbitrary sharding, build one plan
    from all global scores and pass it to every shard.
    """

    if router_scores is None:
        router_scores = router_logits
    if router_scores is None:
        raise ValueError("router_scores or router_logits is required")
    scores = _as_score_matrix(router_scores)
    num_tokens, num_experts = scores.shape
    if global_num_tokens is not None:
        global_num_tokens = int(global_num_tokens)
        if global_num_tokens < num_tokens:
            raise ValueError("global_num_tokens cannot be smaller than the local token count")
    else:
        global_num_tokens = num_tokens

    ids = validate_token_ids(token_ids, num_tokens, scores.device)
    # Canonical ordering makes routing independent of sample shuffle order.
    order = torch.argsort(ids, stable=True)
    sorted_ids = ids.index_select(0, order)
    sorted_scores = scores.index_select(0, order)

    gating = topk_gating(
        sorted_scores,
        top_k,
        score_mode=score_mode,
        weight_mode=weight_mode,
    )
    route_capacity = compute_capacity(
        global_num_tokens,
        num_experts,
        top_k=top_k,
        capacity_factor=capacity_factor,
        capacity=capacity,
    )

    selected_experts = gating.expert_indices
    accepted = torch.zeros_like(selected_experts, dtype=torch.bool)
    if num_tokens and route_capacity > 0:
        priority = torch.gather(
            gating.gate_probs.detach(), dim=-1, index=selected_experts
        )
        flat_experts = selected_experts.reshape(-1)
        flat_priority = priority.reshape(-1)
        route_token_positions = torch.arange(
            num_tokens, device=scores.device
        ).repeat_interleave(top_k)
        flat_capacity = torch.zeros(
            num_tokens * top_k, dtype=torch.bool, device=scores.device
        )
        for expert_id in range(num_experts):
            candidate_mask = flat_experts == expert_id
            if not bool(candidate_mask.any()):
                continue
            candidate_priority = flat_priority[candidate_mask]
            candidate_token_ids = sorted_ids.index_select(0, route_token_positions[candidate_mask])
            flat_capacity[candidate_mask] = _capacity_select(
                candidate_priority,
                candidate_token_ids,
                route_capacity,
            )
        accepted = flat_capacity.view(num_tokens, top_k)

    return RoutingPlan(
        num_tokens=num_tokens,
        num_experts=num_experts,
        top_k=top_k,
        capacity=route_capacity,
        capacity_factor=float(capacity_factor),
        token_ids=sorted_ids,
        original_positions=order,
        selected_experts=selected_experts,
        accepted=accepted,
        gate_probs=gating.gate_probs,
        score_mode=score_mode,
        weight_mode=weight_mode,
    )


class TopKRouter(torch.nn.Module):
    """Stateless deterministic Top-k router with a global capacity plan."""

    def __init__(
        self,
        num_experts: int,
        top_k: int = 2,
        *,
        capacity_factor: float = 1.25,
        capacity: Optional[int] = None,
        score_mode: str = "logits",
        weight_mode: str = "topk_softmax",
    ) -> None:
        super().__init__()
        if num_experts <= 0:
            raise ValueError("num_experts must be positive")
        if top_k <= 0 or top_k > num_experts:
            raise ValueError("top_k must be in [1, num_experts]")
        self.num_experts = int(num_experts)
        self.top_k = int(top_k)
        self.capacity_factor = float(capacity_factor)
        self.capacity = capacity
        self.score_mode = score_mode
        self.weight_mode = weight_mode

    def gate(self, router_scores: Tensor) -> GatingResult:
        return topk_gating(
            router_scores,
            self.top_k,
            score_mode=self.score_mode,
            weight_mode=self.weight_mode,
        )

    def plan(
        self,
        router_scores: Optional[Tensor] = None,
        token_ids=None,
        *,
        router_logits: Optional[Tensor] = None,
        global_num_tokens: Optional[int] = None,
        capacity: Optional[int] = None,
        capacity_factor: Optional[float] = None,
    ) -> RoutingPlan:
        if router_scores is None:
            router_scores = router_logits
        return build_routing_plan(
            router_scores,
            top_k=self.top_k,
            capacity_factor=self.capacity_factor
            if capacity_factor is None
            else capacity_factor,
            capacity=self.capacity if capacity is None else capacity,
            token_ids=token_ids,
            global_num_tokens=global_num_tokens,
            score_mode=self.score_mode,
            weight_mode=self.weight_mode,
        )

    def forward(
        self,
        router_scores: Optional[Tensor] = None,
        token_ids=None,
        **kwargs,
    ) -> RoutingPlan:
        if router_scores is None:
            router_scores = kwargs.pop("router_logits", None)
        return self.plan(router_scores, token_ids=token_ids, **kwargs)

    def aux_loss(self, router_scores: Tensor, expert_indices: Optional[Tensor] = None) -> Tensor:
        gating = self.gate(router_scores)
        if expert_indices is None:
            expert_indices = gating.expert_indices
        return load_balance_loss(
            gating.gate_probs,
            expert_indices,
            num_experts=self.num_experts,
        )


SparseRouter = TopKRouter


def combine_shard_outputs(outputs, token_ids, *, total_tokens: Optional[int] = None) -> Tensor:
    """Concatenate shard outputs in ascending global-token order."""

    if len(outputs) != len(token_ids):
        raise ValueError("outputs and token_ids must have the same number of shards")
    if not outputs:
        if total_tokens is None:
            raise ValueError("total_tokens is required when there are no shards")
        return torch.empty(0)
    first = outputs[0]
    if any(output.shape[1:] != first.shape[1:] for output in outputs):
        raise ValueError("all shard outputs must have the same trailing shape")
    flat_outputs = torch.cat(list(outputs), dim=0)
    flat_ids = torch.cat(
        [torch.as_tensor(ids, device=first.device, dtype=torch.long).reshape(-1) for ids in token_ids],
        dim=0,
    )
    if total_tokens is not None and flat_ids.numel() != int(total_tokens):
        raise ValueError("token_ids do not cover total_tokens")
    if flat_ids.numel() > 1:
        sorted_ids = torch.sort(flat_ids, stable=True).values
        if not torch.equal(sorted_ids[1:], sorted_ids[:-1]):
            raise ValueError("token_ids must be globally unique")
    order = torch.argsort(flat_ids, stable=True)
    return flat_outputs.index_select(0, order)
