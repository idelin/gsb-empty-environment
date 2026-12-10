"""Streaming multiclass evaluation package (stdlib only).

The canonical implementation lives in the top-level ``multiclass_eval``
module; this package re-exports its public API for convenient imports::

    from streaming_multiclass import StreamingMulticlassEvaluator, evaluate
"""

from multiclass_eval import (  # noqa: F401
    __version__,
    EvalError,
    ExactSum,
    SampleFeatures,
    BinReport,
    EvalResult,
    StreamingMulticlassEvaluator,
    MulticlassEvalAccumulator,
    StreamingMulticlassMetrics,
    StreamingECE,
    OnlineMulticlassEvaluator,
    sample_features,
    stable_cross_entropy,
    bin_index,
    evaluate,
    cross_entropy,
    expected_calibration_error,
    compute_cross_entropy,
    compute_ece,
    calculate_ece,
    weighted_accuracy,
    merge_evaluators,
    MulticlassEvaluator,
    StreamEvaluator,
)

__all__ = [
    "__version__",
    "EvalError",
    "ExactSum",
    "SampleFeatures",
    "BinReport",
    "EvalResult",
    "StreamingMulticlassEvaluator",
    "MulticlassEvalAccumulator",
    "StreamingMulticlassMetrics",
    "StreamingECE",
    "OnlineMulticlassEvaluator",
    "sample_features",
    "stable_cross_entropy",
    "bin_index",
    "evaluate",
    "cross_entropy",
    "expected_calibration_error",
    "compute_cross_entropy",
    "compute_ece",
    "calculate_ece",
    "weighted_accuracy",
    "merge_evaluators",
    "MulticlassEvaluator",
    "StreamEvaluator",
]
