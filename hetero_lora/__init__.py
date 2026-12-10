"""Heterogeneous multi-adapter LoRA batch alignment for CPU tensor runtimes.

The module routes every request to its own compute slot, groups adapters by
identity/rank and evaluates each rank group with its exact rank dimension
(never padded to the maximum rank in the batch).  Rank-0 / adapter-less
requests pass through the shared base weights unchanged.

Main API
--------
* :class:`HeteroLoRABatchEngine` -- grouped, slot-routed batch forward.
* :class:`MultiAdapterInferenceHost` -- registry + slot scheduling host.
* :func:`hetero_lora_batch_forward` -- one-shot functional API.
* :class:`LoRAAdapter`, :class:`BatchRequest`, :class:`RoutingPlan`.

NumPy is the only required dependency.  CPU ``torch.Tensor`` inputs are also
accepted and tensors of the same kind/dtype are returned.
"""

from .types import (
    BatchRequest,
    BatchResult,
    LoRAAdapter,
    RankGroupPlan,
    RouteEntry,
    RoutingPlan,
)
from .routing import build_routing, resolve_feature_partition
from .engine import HeteroLoRABatchEngine, hetero_lora_batch_forward
from .host import MultiAdapterInferenceHost
from .reference import reference_request, sequential_reference

__version__ = "0.1.0"


def _alias(cls):
    return cls


HeteroLoRABatcher = HeteroLoRABatchEngine
LoRABatchAligner = HeteroLoRABatchEngine


def aligned_batch_forward(*args, **kwargs):
    return hetero_lora_batch_forward(*args, **kwargs)


def batch_lora_forward(*args, **kwargs):
    return hetero_lora_batch_forward(*args, **kwargs)


__all__ = [
    "__version__",
    "LoRAAdapter",
    "AdapterConfig",
    "BatchRequest",
    "RequestSlot",
    "BatchResult",
    "RouteEntry",
    "RankGroupPlan",
    "RoutingPlan",
    "HeteroLoRABatchEngine",
    "HeteroLoRABatcher",
    "LoRABatchAligner",
    "MultiAdapterInferenceHost",
    "hetero_lora_batch_forward",
    "aligned_batch_forward",
    "batch_lora_forward",
    "build_routing",
    "resolve_feature_partition",
    "reference_request",
    "sequential_reference",
]

AdapterConfig = LoRAAdapter
RequestSlot = BatchRequest
