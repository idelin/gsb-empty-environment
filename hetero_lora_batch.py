"""Root-level compatibility entry for the heterogeneous LoRA batch module.

The canonical implementation lives in the :mod:`hetero_lora` package.  This
module re-exports its public API so both ``import hetero_lora`` and
``import hetero_lora_batch`` / ``from hetero_lora_batch import ...`` work when
the workspace root is on ``sys.path``.
"""

from hetero_lora import (  # noqa: F401
    AdapterConfig,
    BatchRequest,
    BatchResult,
    HeteroLoRABatchEngine,
    HeteroLoRABatcher,
    LoRAAdapter,
    LoRABatchAligner,
    MultiAdapterInferenceHost,
    RequestSlot,
    RoutingPlan,
    aligned_batch_forward,
    batch_lora_forward,
    build_routing,
    hetero_lora_batch_forward,
    reference_request,
    sequential_reference,
)
from hetero_lora.acceptance import main as run_acceptance  # noqa: F401
from hetero_lora.stress import build_mixed_scenario  # noqa: F401

__all__ = [
    "LoRAAdapter",
    "AdapterConfig",
    "BatchRequest",
    "RequestSlot",
    "BatchResult",
    "RoutingPlan",
    "HeteroLoRABatchEngine",
    "HeteroLoRABatcher",
    "LoRABatchAligner",
    "MultiAdapterInferenceHost",
    "hetero_lora_batch_forward",
    "aligned_batch_forward",
    "batch_lora_forward",
    "build_routing",
    "reference_request",
    "sequential_reference",
    "build_mixed_scenario",
    "run_acceptance",
]


if __name__ == "__main__":
    raise SystemExit(run_acceptance())
