"""常规入口别名：完整实现见 ``rank_agreement.py``（纯标准库）。

本文件仅做再导出，方便以 ``solution`` 为模块名的宿主/评测直接导入。
"""

from rank_agreement import (
    RankAgreementError,
    RankAgreementResult,
    RankAgreementAggregator,
    StreamingRankAgreement,
    RankCorrelationAggregator,
    compute_rank_agreement,
    rank_agreement,
    aggregate_rank_agreement,
    multi_rank_correlation,
    rank_correlation_matrix,
    spearman_matrix,
    correlation_matrix,
    rank_correlation,
    spearman_correlation_matrix,
    agreement_coefficient,
    overall_agreement,
    concordance_coefficient,
    kendall_w,
)

__all__ = [
    "RankAgreementError",
    "RankAgreementResult",
    "RankAgreementAggregator",
    "StreamingRankAgreement",
    "RankCorrelationAggregator",
    "compute_rank_agreement",
    "rank_agreement",
    "aggregate_rank_agreement",
    "multi_rank_correlation",
    "rank_correlation_matrix",
    "spearman_matrix",
    "correlation_matrix",
    "rank_correlation",
    "spearman_correlation_matrix",
    "agreement_coefficient",
    "overall_agreement",
    "concordance_coefficient",
    "kendall_w",
]
