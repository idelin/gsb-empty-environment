"""Cross-shard AdaLN-Zero alignment for CPU DiT training hosts."""

from importlib import import_module

from .sharding import ShardPlan, balanced_shard_sizes, make_shard_plan

__version__ = "0.1.0"

_TORCH_EXPORTS = {
    "DEFAULT_TOLERANCE": ("cross_shard_adaln.checks", "DEFAULT_TOLERANCE"),
    "TRAIN_STEPS": ("cross_shard_adaln.checks", "TRAIN_STEPS"),
    "run_alignment_case": ("cross_shard_adaln.checks", "run_alignment_case"),
    "run_default_suite": ("cross_shard_adaln.checks", "run_default_suite"),
    "CrossShardAdaLNZero": ("cross_shard_adaln.module", "CrossShardAdaLNZero"),
    "ShardedAdaLNProjection": ("cross_shard_adaln.module", "ShardedAdaLNProjection"),
    "global_layer_norm_shards": (
        "cross_shard_adaln.module",
        "global_layer_norm_shards",
    ),
    "SingleCopyAdaLNZero": ("cross_shard_adaln.reference", "SingleCopyAdaLNZero"),
}

__all__ = [
    "DEFAULT_TOLERANCE",
    "TRAIN_STEPS",
    "CrossShardAdaLNZero",
    "ShardPlan",
    "ShardedAdaLNProjection",
    "SingleCopyAdaLNZero",
    "balanced_shard_sizes",
    "global_layer_norm_shards",
    "make_shard_plan",
    "run_alignment_case",
    "run_default_suite",
]


def __getattr__(name: str):
    if name in _TORCH_EXPORTS:
        module_name, attribute_name = _TORCH_EXPORTS[name]
        try:
            return getattr(import_module(module_name), attribute_name)
        except ModuleNotFoundError as exc:
            if exc.name == "torch":
                raise ImportError(
                    f"{name} requires PyTorch; install the cpu extra or use "
                    "cross_shard_adaln.numpy_contract for the NumPy checker."
                ) from exc
            raise
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
