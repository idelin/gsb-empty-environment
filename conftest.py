"""Pytest bootstrap: build the in-place C extension before test collection."""
import os
import sys

ROOT = os.path.dirname(os.path.abspath(__file__))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from bootstrap import ensure_extension  # noqa: E402

ensure_extension()
