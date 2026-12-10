"""Convenience top-level alias for :mod:`multiclass_eval`.

The canonical implementation lives in ``multiclass_eval.py`` (also exported by
the ``streaming_multiclass`` package). This module re-exports the same public
API for callers that prefer the shorter ``streaming_eval`` import name.
"""

from multiclass_eval import *  # noqa: F401,F403
from multiclass_eval import __all__ as __all__
from multiclass_eval import __version__  # noqa: F401
