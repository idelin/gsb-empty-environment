"""``w09_fd12e65c49`` -- batched entropy-regularised optimal transport."""

from __future__ import annotations

from .core import (
    BalancedOT,
    EntropicOT,
    EntropyOT,
    EntropyRegularizedOT,
    OT,
    Sinkhorn,
    SinkhornOT,
    UnbalancedKL,
    batched_sinkhorn,
    entropy_ot,
    entropy_ot_sinkhorn,
    entropy_regularized_ot,
    optimal_transport,
    sinkhorn,
    sinkhorn_ot,
    solve,
    solve_batch,
    solve_ot,
    sinkhorn_balanced,
    sinkhorn_unbalanced,
    balanced_sinkhorn,
    unbalanced_sinkhorn,
    transport_plan,
    sinkhorn_knopp,
    sinkhorn_entropic,
    transport_cost,
    wasserstein_cost,
)
from ._types import (
    DualPotential,
    EntropyOTResult,
    MarginalError,
    OTResult,
    TransportCost,
    TransportPlan,
    TransportPlanResult,
    Wasserstein,
    WassersteinCost,
    marginal_error,
)
from ._cost import CostMatrix


def native_available() -> bool:
    from . import _native

    return _native.available()


def native_error():
    from . import _native

    return _native.unavailable_reason()


__version__ = "0.1.0"
NATIVE_AVAILABLE = native_available()
NATIVE_ERROR = native_error()

__all__ = [
    "BalancedOT",
    "UnbalancedKL",
    "EntropyOT",
    "Sinkhorn",
    "SinkhornOT",
    "EntropicOT",
    "EntropyRegularizedOT",
    "OT",
    "TransportPlan",
    "TransportPlanResult",
    "EntropyOTResult",
    "OTResult",
    "DualPotential",
    "CostMatrix",
    "WassersteinCost",
    "Wasserstein",
    "TransportCost",
    "MarginalError",
    "marginal_error",
    "transport_cost",
    "wasserstein_cost",
    "sinkhorn",
    "sinkhorn_balanced",
    "sinkhorn_unbalanced",
    "balanced_sinkhorn",
    "unbalanced_sinkhorn",
    "transport_plan",
    "sinkhorn_knopp",
    "sinkhorn_entropic",
    "entropy_ot",
    "entropy_ot_sinkhorn",
    "sinkhorn_ot",
    "solve",
    "solve_ot",
    "solve_batch",
    "batched_sinkhorn",
    "optimal_transport",
    "entropy_regularized_ot",
    "native_available",
    "native_error",
    "NATIVE_AVAILABLE",
    "NATIVE_ERROR",
]

