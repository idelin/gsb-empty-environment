#!/usr/bin/env python3
"""Run the full numerical acceptance suite without pytest.

Usage::

    python tests/run_all.py            # same as: python -m shard_align.verify
    python tests/run_all.py --quick

For the pytest-style assertions (including gradcheck and the negative control)
use ``pytest -q`` from the repository root.
"""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from shard_align.verify import main  # noqa: E402


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
