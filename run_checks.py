#!/usr/bin/env python3
"""Run the delivered verification suite without requiring pytest.

Usage:
    python run_checks.py

Exit code is 0 only when every ``test_*`` check in
``tests/test_cross_shard_anchor_swa.py`` passes.  With pytest installed the same
file is collected normally (``pytest -q``).
"""

from __future__ import annotations

import importlib.util
import os
import sys
import traceback

ROOT = os.path.dirname(os.path.abspath(__file__))
TEST_PATH = os.path.join(ROOT, "tests", "test_cross_shard_anchor_swa.py")


def main() -> int:
    if ROOT not in sys.path:
        sys.path.insert(0, ROOT)
    spec = importlib.util.spec_from_file_location(
        "cross_shard_anchor_swa_tests", TEST_PATH
    )
    if spec is None or spec.loader is None:
        print(f"cannot load test module from {TEST_PATH}")
        return 2
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)

    test_names = sorted(name for name in dir(module) if name.startswith("test_"))
    failures = 0
    for name in test_names:
        test = getattr(module, name)
        if not callable(test):
            continue
        try:
            test()
        except Exception:  # noqa: BLE001 - reported as a check failure
            failures += 1
            print(f"FAIL {name}")
            traceback.print_exc()
        else:
            print(f"PASS {name}")

    print(f"\n{len(test_names) - failures}/{len(test_names)} checks passed")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
