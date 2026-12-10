"""Dynamic left/right padding alignment for decoder inference batches."""

from __future__ import annotations

from .planning import (
    PADDING_SIDES,
    PaddingAlignmentError,
    PaddingPlan,
    build_padding_plan,
    plan_from_padded_batch,
)

__all__ = [
    "PADDING_SIDES",
    "PaddingAlignmentError",
    "PaddingPlan",
    "build_padding_plan",
    "plan_from_padded_batch",
]

try:
    import torch  # noqa: F401

    from .torch_alignment import (
        AlignedInferenceHost,
        AlignedBatchResult,
        AlignedDecoderLayer,
        AlignedDecoderModel,
        DecodeStepResult,
        pad_sequences,
        KVCache,
        RotaryEmbedding,
        SingleSequenceResult,
        TorchPaddingPlan,
        build_segment_allowed_mask,
        build_torch_plan,
        decode_step,
        forward_batch,
        generate_batch,
        single_sequence_forward,
    )

    __all__.extend(
        [
            "AlignedInferenceHost",
            "AlignedBatchResult",
            "AlignedDecoderLayer",
            "AlignedDecoderModel",
            "DecodeStepResult",
            "pad_sequences",
            "KVCache",
            "RotaryEmbedding",
            "SingleSequenceResult",
            "TorchPaddingPlan",
            "build_segment_allowed_mask",
            "build_torch_plan",
            "decode_step",
            "forward_batch",
            "generate_batch",
            "single_sequence_forward",
            "aligned_batch_forward",
            "reference_single_forward",
            "create_padding_plan",
            "repair_padded_batch",
        ]
    )

    aligned_batch_forward = forward_batch
    reference_single_forward = single_sequence_forward
    create_padding_plan = build_padding_plan
    from .planning import plan_from_padded_batch as repair_padded_batch
    inference_host = AlignedInferenceHost
except ImportError:
    pass


aligned_batch_forward = globals().get("forward_batch")
reference_single_forward = globals().get("single_sequence_forward")
create_padding_plan = build_padding_plan
repair_padded_batch = plan_from_padded_batch
AlignedInferenceHost = globals().get("AlignedInferenceHost")
inference_host = globals().get("inference_host")
