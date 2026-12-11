"""Compatibility filename for the distributed CTC loss module."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from distributed_ctc import *  # noqa: F401,F403
from distributed_ctc import __all__ as _all__

__all__ = _all__
