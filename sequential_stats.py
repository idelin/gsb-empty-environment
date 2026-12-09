"""Short package-like alias module for :mod:`sequential_monitor`."""

from sequential_monitor import *  # noqa: F401,F403
import sequential_monitor as _core

__all__ = _core.__all__
__version__ = _core.__version__
