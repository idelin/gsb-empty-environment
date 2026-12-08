"""Load-balancing loss aliases."""

from .routing import (  # noqa: F401
    LoadBalanceStats,
    aux_loss,
    compute_aux_loss,
    load_balance_loss,
    load_balancing_loss,
    load_balance_stats,
)

LoadBalanceLoss = load_balance_loss
auxiliary_loss = load_balance_loss

__all__ = [
    "LoadBalanceLoss",
    "LoadBalanceStats",
    "aux_loss",
    "auxiliary_loss",
    "compute_aux_loss",
    "load_balance_loss",
    "load_balancing_loss",
    "load_balance_stats",
]
