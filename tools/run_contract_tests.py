"""Run the workspace contract tests without requiring pytest installation.

The grading environment may use pytest; this runner exists for offline local
verification with bundled Python runtimes.  It implements only the small
subset of pytest APIs used by tests/test_waveform_decimator.py.
"""

from __future__ import annotations

import contextlib
import importlib.util
import sys
import traceback
import types
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))


class _Skipped(Exception):
    pass


class _Raises:
    def __init__(self, expected_exception):
        self.expected_exception = expected_exception

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        if exc_type is None:
            raise AssertionError(
                f"expected {self.expected_exception.__name__} but no exception")
        return issubclass(exc_type, self.expected_exception)


def _parametrize(argnames, argvalues):
    if isinstance(argnames, str):
        names = [name.strip() for name in argnames.split(",") if name.strip()]
    else:
        names = list(argnames)

    def decorator(function):
        cases = []
        for value in argvalues:
            if len(names) == 1:
                kwargs = {names[0]: value}
            elif isinstance(value, dict):
                kwargs = value
            else:
                kwargs = dict(zip(names, value))
            cases.append(kwargs)
        function._contract_param_cases = cases
        return function

    return decorator


pytest_module = types.ModuleType("pytest")
pytest_module.raises = _Raises
pytest_module.skip = lambda reason="": (_ for _ in ()).throw(
    _Skipped(reason))
pytest_module.mark = types.SimpleNamespace(parametrize=_parametrize)
sys.modules["pytest"] = pytest_module

test_path = ROOT / "tests" / "test_waveform_decimator.py"
spec = importlib.util.spec_from_file_location("contract_tests", test_path)
if spec is None or spec.loader is None:
    raise RuntimeError(f"cannot load {test_path}")
test_module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(test_module)

passed = 0
failed = 0
skipped = 0

for attribute_name in sorted(dir(test_module)):
    if not attribute_name.startswith("test_"):
        continue
    function = getattr(test_module, attribute_name)
    cases = getattr(function, "_contract_param_cases", [None])
    for case in cases:
        label = attribute_name
        if case is not None:
            label += f"[{', '.join(f'{key}={value!r}' for key, value in case.items())}]"
        try:
            if case is None:
                function()
            else:
                function(**case)
        except _Skipped as exc:
            skipped += 1
            print(f"SKIP {label}: {exc}")
        except Exception:
            failed += 1
            print(f"FAIL {label}")
            traceback.print_exc()
        else:
            passed += 1
            print(f"PASS {label}")

print(f"\ncontract tests: {passed} passed, {failed} failed, {skipped} skipped")
sys.exit(1 if failed else 0)
