"""Router aliases."""

from .routing import (  # noqa: F401
    GatingResult,
    RoutingPlan,
    SparseRouter,
    TopKRouter,
    aux_loss,
    build_routing_plan,
    compute_capacity,
    compute_aux_loss,
    topk_gating,
)

__all__ = [
    "GatingResult",
    "RoutingPlan",
    "SparseRouter",
    "TopKRouter",
    "aux_loss",
    "build_routing_plan",
    "compute_capacity",
    "compute_aux_loss",
    "topk_gating",
]
