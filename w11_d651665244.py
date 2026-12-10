"""Task-id named alias for the delivered fastknn module.

Some harnesses import the project by its pyproject name; this module
re-exports the full fastknn API under ``w11_d651665244``.
"""

from fastknn import *  # noqa: F401,F403
from fastknn import (  # noqa: F401
    IP,
    L2,
    FastKNN,
    VectorIndex,
    knn_search,
    topk,
    batch_topk,
    search,
    brute_force_topk,
    benchmark,
    __version__,
)
