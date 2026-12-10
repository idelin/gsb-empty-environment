#!/usr/bin/env python3
"""Convenience benchmark entry: ``python benchmark.py --n 1000000 --m 10000``."""

from fastknn.api import main


if __name__ == "__main__":
    raise SystemExit(main())
