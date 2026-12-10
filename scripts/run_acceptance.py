#!/usr/bin/env python3
"""Convenience entry point for the heterogeneous LoRA acceptance stress."""

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from hetero_lora.acceptance import main  # noqa: E402


if __name__ == "__main__":
    raise SystemExit(main())
