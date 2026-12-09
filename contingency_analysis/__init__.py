"""Public API for sparse multi-way contingency-table diagnostics."""

from .core import (
    AnalysisResult,
    AnalysisStatus,
    ContingencyTable,
    MultiwayContingencyTable,
    SparseContingencyTable,
    SparseTable,
    Table,
    analyze,
    analyze_contingency,
    analyze_dense,
    analyze_matrix,
    analyze_table,
    chi2_survival,
    cramers_v,
    export_statistics,
    from_records,
    likelihood_ratio_test,
    merge_shards,
    merge_tables,
    normalized_effect,
)

__all__ = [
    "AnalysisResult",
    "AnalysisStatus",
    "ContingencyTable",
    "MultiwayContingencyTable",
    "SparseContingencyTable",
    "SparseTable",
    "Table",
    "analyze",
    "analyze_contingency",
    "analyze_dense",
    "analyze_matrix",
    "analyze_table",
    "chi2_survival",
    "cramers_v",
    "export_statistics",
    "from_records",
    "likelihood_ratio_test",
    "merge_shards",
    "merge_tables",
    "normalized_effect",
]

__version__ = "0.1.0"
