#!/usr/bin/env python3
"""Build the C extension (if needed) and run the mc_dtw test suite.

This is the canonical correctness gate: unit tests cover the pure-Python
reference contract, native-vs-reference cost/path equivalence on
randomized and edge cases, batch semantics, validation errors, tie
priority and NaN/Inf propagation.
"""
from __future__ import annotations

import os
import sys
import unittest

ROOT = os.path.dirname(os.path.abspath(__file__))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from bootstrap import ensure_extension  # noqa: E402


def main() -> int:
    extension = ensure_extension()
    print(f"[verify] extension: {os.path.relpath(extension, ROOT)}")

    import mc_dtw  # noqa: E402

    print(f"[verify] mc_dtw {mc_dtw.__version__} "
          f"native_available={mc_dtw.native_available()}")
    if not mc_dtw.native_available():
        print("[verify] WARNING: native extension unavailable; running "
              "reference-only tests")

    loader = unittest.TestLoader()
    suite = loader.discover(
        start_dir=os.path.join(ROOT, "tests"),
        pattern="test_*.py",
        top_level_dir=ROOT,
    )
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main())
