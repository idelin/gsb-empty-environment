#!/usr/bin/env python3
"""Command-line entry point for the hftbook benchmark.

Examples:
    python3 bench.py                 # 10M native replay + memory gates
    python3 bench.py --legacy        # also time the slow legacy baseline
    python3 bench.py --n 1000000     # smaller smoke run
"""

from hftbook.bench import main

if __name__ == "__main__":
    raise SystemExit(main())
