"""Smoke test for the root ``benchmark.py`` harness wiring.

Runs the benchmark pipeline on a tiny synthetic batch with the gate
assertion disabled; the real 500x800x16 gate is meant to be run via
``python benchmark.py`` (or ``make bench``).
"""
from __future__ import annotations

import contextlib
import io
import unittest

import mc_dtw

try:
    import benchmark
except Exception as exc:  # pragma: no cover - build/bootstrap issues
    benchmark = None
    BENCHMARK_IMPORT_ERROR = exc
else:
    BENCHMARK_IMPORT_ERROR = None


@unittest.skipIf(benchmark is None,
                 f"benchmark.py unavailable: {BENCHMARK_IMPORT_ERROR}")
@unittest.skipUnless(mc_dtw.native_available(),
                      "mc_dtw._native extension is not built")
class BenchmarkSmokeTest(unittest.TestCase):
    def test_tiny_benchmark_run(self):
        old_min = benchmark.LENGTH_MIN
        old_max = benchmark.LENGTH_MAX
        benchmark.LENGTH_MIN = 24
        benchmark.LENGTH_MAX = 48
        output = io.StringIO()
        try:
            with contextlib.redirect_stdout(output):
                rc = benchmark.main([
                    "--n", "10",
                    "--channels", "4",
                    "--window", "32",
                    "--cutoff", "1000.0",
                    "--ref-pairs", "4",
                    "--py-pairs", "2",
                    "--threads", "1",
                    "--no-gate",
                ])
        finally:
            benchmark.LENGTH_MIN = old_min
            benchmark.LENGTH_MAX = old_max
        self.assertEqual(rc, 0, output.getvalue())
        text = output.getvalue()
        self.assertIn("mc_dtw performance gate", text)
        self.assertIn("[NATIVE C]", text)
        self.assertIn("[SPEEDUP]", text)


if __name__ == "__main__":
    unittest.main()
