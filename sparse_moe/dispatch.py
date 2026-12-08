"""Dispatch and expert-layer aliases."""

from .layers import (  # noqa: F401
    DispatchResult,
    ExpertDispatch,
    MLPExpert,
    SparseMoE,
    route_and_dispatch,
    route_shards,
)
from .routing import combine_shard_outputs  # noqa: F401

dispatch_tokens = route_and_dispatch
dispatch_experts = route_and_dispatch
topk_dispatch = route_and_dispatch

__all__ = [
    "DispatchResult",
    "ExpertDispatch",
    "MLPExpert",
    "SparseMoE",
    "combine_shard_outputs",
    "dispatch_experts",
    "dispatch_tokens",
    "route_and_dispatch",
    "route_shards",
    "topk_dispatch",
]
