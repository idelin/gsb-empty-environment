"""Sparse mixture-of-experts routing and dispatch for CPU PyTorch."""

from .layers import (
    DispatchResult,
    ExpertDispatch,
    MLPExpert,
    SparseMoE,
    route_and_dispatch,
    route_shards,
)
from .routing import (
    GatingResult,
    LoadBalanceStats,
    RoutingPlan,
    SparseRouter,
    TopKRouter,
    aux_loss,
    build_routing_plan,
    combine_shard_outputs,
    compute_capacity,
    compute_aux_loss,
    load_balance_loss,
    load_balancing_loss,
    load_balance_stats,
    topk_gating,
    validate_token_ids,
)


SparseMoELayer = SparseMoE
SparseMoERouter = TopKRouter
MoE = SparseMoE
MoELayer = SparseMoE
MoERouter = TopKRouter
LoadBalanceLoss = load_balance_loss
Dispatcher = ExpertDispatch
topk_dispatch = route_and_dispatch
dispatch_experts = route_and_dispatch
dispatch_tokens = route_and_dispatch
auxiliary_loss = load_balance_loss

__all__ = [
    "DispatchResult",
    "Dispatcher",
    "ExpertDispatch",
    "GatingResult",
    "LoadBalanceLoss",
    "LoadBalanceStats",
    "MLPExpert",
    "MoE",
    "MoELayer",
    "MoERouter",
    "RoutingPlan",
    "SparseMoE",
    "SparseMoELayer",
    "SparseMoERouter",
    "SparseRouter",
    "TopKRouter",
    "aux_loss",
    "auxiliary_loss",
    "build_routing_plan",
    "combine_shard_outputs",
    "compute_capacity",
    "compute_aux_loss",
    "dispatch_experts",
    "dispatch_tokens",
    "load_balance_loss",
    "load_balancing_loss",
    "load_balance_stats",
    "route_and_dispatch",
    "route_shards",
    "topk_gating",
    "topk_dispatch",
    "validate_token_ids",
]

__version__ = "0.1.0"
