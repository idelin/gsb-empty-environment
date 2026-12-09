import math
import os
import random
import sys
import time
import unittest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import autocorr_diagnostics as acd


def lcg_values(count, seed=20261210):
    rng = random.Random(seed)
    values = []
    for _ in range(count):
        values.append(
            (rng.random() + rng.random() + rng.random() - 1.5) * 2.0
        )
    return values


def ar1(count, phi, seed):
    rng = random.Random(seed)
    value = 0.0
    values = []
    for _ in range(count):
        innovation = (
            rng.random() + rng.random() + rng.random() - 1.5
        ) * 2.0
        value = phi * value + innovation
        values.append(value)
    return values


def sine_wave(count, period, amplitude=1.0):
    return [
        amplitude * math.cos(2.0 * math.pi * index / period)
        for index in range(count)
    ]


def assert_finite_positive_diagnostic(testcase, result):
    testcase.assertGreaterEqual(result.long_run_variance, 0.0)
    testcase.assertTrue(math.isfinite(result.long_run_variance))
    testcase.assertGreater(result.autocorrelation_time, 0.0)
    testcase.assertTrue(math.isfinite(result.autocorrelation_time))
    testcase.assertGreater(result.effective_sample_size, 0.0)
    testcase.assertTrue(math.isfinite(result.effective_sample_size))
    testcase.assertTrue(all(math.isfinite(value) for value in result.acf))


class AutocorrelationInvariantTests(unittest.TestCase):
    def test_white_noise_ess_near_sample_count(self):
        series = lcg_values(20000, seed=17)
        result = acd.diagnose_series(series, max_lag=63, acf_lags=16)
        assert_finite_positive_diagnostic(self, result)
        self.assertGreater(result.effective_sample_size, 0.8 * len(series))
        self.assertLess(result.effective_sample_size, 1.25 * len(series))
        self.assertAlmostEqual(result.acf[0], 1.0, places=15)

    def test_shift_by_million_is_invariant(self):
        sequences = [
            ar1(3000, 0.92, 101),
            sine_wave(4000, 137),
            lcg_values(2500, seed=202),
        ]
        for series in sequences:
            shifted = [value + 1_000_000.0 for value in series]
            base = acd.diagnose_series(
                series, max_lag=255, acf_lags=24, chain_id="base"
            )
            moved = acd.diagnose_series(
                shifted, max_lag=255, acf_lags=24, chain_id="shifted"
            )

            self.assertEqual(base.n, moved.n)
            self.assertEqual(len(base.acf), len(moved.acf))
            for left, right in zip(base.acf, moved.acf):
                self.assertLessEqual(abs(left - right), 1e-10)
            self.assertTrue(
                math.isclose(
                    base.long_run_variance,
                    moved.long_run_variance,
                    rel_tol=1e-9,
                    abs_tol=1e-12,
                )
            )
            self.assertTrue(
                math.isclose(
                    base.autocorrelation_time,
                    moved.autocorrelation_time,
                    rel_tol=1e-9,
                    abs_tol=1e-12,
                )
            )
            self.assertTrue(
                math.isclose(
                    base.effective_sample_size,
                    moved.effective_sample_size,
                    rel_tol=1e-9,
                    abs_tol=1e-12,
                )
            )

    def test_positive_scale_has_quadratic_lrv_and_invariant_ess(self):
        series = ar1(6000, 0.88, 303)
        scale = 3.75
        scaled = [value * scale for value in series]
        base = acd.diagnose_series(series, max_lag=255, acf_lags=16)
        enlarged = acd.diagnose_series(scaled, max_lag=255, acf_lags=16)

        self.assertTrue(
            math.isclose(
                enlarged.long_run_variance,
                scale * scale * base.long_run_variance,
                rel_tol=1e-10,
                abs_tol=1e-12,
            )
        )
        self.assertTrue(
            math.isclose(
                enlarged.autocorrelation_time,
                base.autocorrelation_time,
                rel_tol=1e-10,
                abs_tol=1e-12,
            )
        )
        self.assertTrue(
            math.isclose(
                enlarged.effective_sample_size,
                base.effective_sample_size,
                rel_tol=1e-10,
                abs_tol=1e-12,
            )
        )
        for left, right in zip(base.acf, enlarged.acf):
            self.assertLessEqual(abs(left - right), 1e-10)

    def test_adversarial_autocorrelation_structures_are_safe(self):
        cases = []
        for period in (7, 37, 100, 1000):
            cases.append(sine_wave(5000, period))
        for phi in (0.999, -0.999, 0.9, -0.9, 0.0):
            cases.append(ar1(5000, phi, int(abs(phi) * 10000) + 11))
        cases.append([1.0 if index % 2 == 0 else -1.0 for index in range(4000)])
        cases.append(
            [
                math.sin(index / 17.0) * math.cos(index / 5.0)
                + 0.3 * math.sin(index / 3.0)
                for index in range(6000)
            ]
        )

        for series in cases:
            for max_lag in (0, 1, 31, 255):
                result = acd.diagnose_series(
                    series, max_lag=max_lag, acf_lags=8
                )
                assert_finite_positive_diagnostic(self, result)
                self.assertFalse(math.isnan(result.long_run_variance))

    def test_large_shift_and_scale_together(self):
        series = sine_wave(3000, 97)
        transformed = [(value + 1_000_000.0) * 128.0 for value in series]
        base = acd.diagnose_series(series, max_lag=127, acf_lags=8)
        result = acd.diagnose_series(transformed, max_lag=127, acf_lags=8)
        expected_lrv_scale = 128.0 * 128.0
        self.assertTrue(
            math.isclose(
                result.long_run_variance,
                expected_lrv_scale * base.long_run_variance,
                rel_tol=1e-8,
                abs_tol=1e-10,
            )
        )
        self.assertTrue(
            math.isclose(
                result.effective_sample_size,
                base.effective_sample_size,
                rel_tol=1e-8,
            )
        )

    def test_auto_bandwidth_path_is_shift_stable(self):
        series = sine_wave(5000, 137)
        base = acd.diagnose_series(series)
        moved = acd.diagnose_series([value + 1_000_000.0 for value in series])

        self.assertGreater(base.max_lag, 0)
        self.assertEqual(base.max_lag, moved.max_lag)
        assert_finite_positive_diagnostic(self, base)
        assert_finite_positive_diagnostic(self, moved)
        self.assertTrue(
            math.isclose(
                base.long_run_variance,
                moved.long_run_variance,
                rel_tol=1e-8,
                abs_tol=1e-10,
            )
        )
        self.assertTrue(
            math.isclose(
                base.effective_sample_size,
                moved.effective_sample_size,
                rel_tol=1e-8,
            )
        )


class DegenerateInputTests(unittest.TestCase):
    def test_constant_chain_returns_deterministic_degradation(self):
        result = acd.diagnose_series([42.0] * 1000, max_lag=64)
        self.assertTrue(result.degraded)
        self.assertIn("constant_chain", result.reasons)
        self.assertEqual(result.long_run_variance, 0.0)
        self.assertEqual(result.variance, 0.0)
        self.assertEqual(result.autocorrelation_time, 1.0)
        self.assertEqual(result.effective_sample_size, 1000.0)
        self.assertEqual(result.acf[0], 1.0)
        self.assertTrue(all(value == 0.0 for value in result.acf[1:]))

        shifted = acd.diagnose_series([1_000_042.0] * 1000)
        scaled = acd.diagnose_series([42.0 * 9.0] * 1000)
        self.assertEqual(shifted.effective_sample_size, result.effective_sample_size)
        self.assertEqual(scaled.effective_sample_size, result.effective_sample_size)

    def test_empty_and_short_sequences(self):
        empty = acd.diagnose_series([])
        self.assertTrue(empty.degraded)
        self.assertIn("empty_sequence", empty.reasons)
        self.assertGreater(empty.effective_sample_size, 0.0)

        one = acd.diagnose_series([3.0])
        self.assertTrue(one.degraded)
        self.assertEqual(one.effective_sample_size, 1.0)

        two = acd.diagnose_series([1.0, 2.0], max_lag=1)
        self.assertTrue(two.degraded)
        self.assertIn("short_sequence", two.reasons)
        assert_finite_positive_diagnostic(self, two)

    def test_non_finite_values_return_safe_diagnosis(self):
        for bad in (float("nan"), float("inf"), float("-inf")):
            result = acd.diagnose_series([1.0, 2.0, bad, 4.0])
            self.assertTrue(result.degraded)
            self.assertEqual(result.status, "degraded")
            self.assertEqual(result.reasons[0], "non_finite")
            self.assertTrue(math.isfinite(result.mean))
            self.assertTrue(math.isfinite(result.long_run_variance))
            self.assertTrue(math.isfinite(result.effective_sample_size))
            self.assertTrue(all(math.isfinite(value) for value in result.acf))

        chain = acd.ChainDiagnostics().add_chunk([1.0, 2.0]).add_value(float("nan"))
        result = chain.result()
        self.assertTrue(result.degraded)
        self.assertEqual(result.reasons, ("non_finite",))


class StreamingAndMergeTests(unittest.TestCase):
    def test_chunk_size_does_not_change_result(self):
        series = ar1(5000, 0.94, 404)
        whole = acd.diagnose_series(
            series, max_lag=127, acf_lags=24, chain_id="whole"
        )

        for chunk_size in (1, 7, 64, 1000):
            chain = acd.ChainDiagnostics(
                max_lag=127, acf_lags=24, chain_id="whole"
            )
            for start in range(0, len(series), chunk_size):
                chain.add_chunk(series[start : start + chunk_size])
            chunked = chain.result()
            self.assertEqual(chunked, whole)

    def test_generator_chunks_are_supported(self):
        series = lcg_values(1000, seed=505)
        chain = acd.ChainDiagnostics(max_lag=31, acf_lags=8)
        chain.add_chunk((value for value in series[:300]))
        chain.add_chunk(iter(series[300:]))
        result = chain.result()
        expected = acd.diagnose_series(series, max_lag=31, acf_lags=8)
        self.assertEqual(result, expected)

    def test_merge_is_permutation_invariant(self):
        chains = []
        reports = []
        for index, seed in enumerate((601, 602, 603)):
            chain = acd.ChainDiagnostics(
                max_lag=127, acf_lags=16, chain_id=f"chain-{index}"
            )
            chain.add_chunk(ar1(4000, 0.9 + index * 0.025, seed))
            chains.append(chain)
            reports.append(chain.result())

        orders = ([0, 1, 2], [2, 1, 0], [1, 0, 2], [0, 2, 1])
        merged = [
            acd.merge_diagnostics([reports[index] for index in order], chain_id="all")
            for order in orders
        ]
        for result in merged[1:]:
            self.assertEqual(result, merged[0])

        assert_finite_positive_diagnostic(self, merged[0])
        self.assertEqual(merged[0].n, 12000)
        self.assertEqual(len(merged[0].acf), 17)
        self.assertEqual(merged[0].acf[0], 1.0)

        via_chains = acd.merge_chains(chains, chain_id="all")
        self.assertEqual(via_chains, merged[0])
        variadic = acd.merge_diagnostics(
            reports[0], reports[1], reports[2], chain_id="all"
        )
        self.assertEqual(variadic, merged[0])

    def test_merge_has_no_cross_chain_boundary_correlation(self):
        first = acd.ChainDiagnostics(max_lag=1, acf_lags=1, chain_id="a")
        first.add_chunk([0.0, 1.0])
        second = acd.ChainDiagnostics(max_lag=1, acf_lags=1, chain_id="b")
        second.add_chunk([100.0, 99.0])

        merged = acd.merge_diagnostics([first.result(), second.result()])
        self.assertEqual(merged.n, 4)
        self.assertAlmostEqual(merged.acf[1], -0.5, places=12)
        self.assertAlmostEqual(merged.kernel_quadratic, 0.5, places=12)
        self.assertAlmostEqual(merged.sum_squares, 1.0, places=12)

        naive_concatenated = acd.diagnose_series([0.0, 1.0, 100.0, 99.0], max_lag=1)
        self.assertNotAlmostEqual(merged.acf[1], naive_concatenated.acf[1], places=2)

    def test_multi_chain_collector_and_diagnose_chains(self):
        chain_sets = [lcg_values(1200, seed=701), lcg_values(1200, seed=702)]
        collector = acd.MultiChainDiagnostics(max_lag=63, acf_lags=8)
        collector.add_chain("a", chain_sets[0])
        collector.add_chunk("b", chain_sets[1])
        collected = collector.result(chain_id="collector")
        functional = acd.diagnose_chains(
            chain_sets, max_lag=63, acf_lags=8
        )
        self.assertEqual(collected.n, functional.n)
        self.assertAlmostEqual(
            collected.long_run_variance,
            functional.long_run_variance,
            places=12,
        )
        assert_finite_positive_diagnostic(self, collected)


@unittest.skipUnless(os.environ.get("GSB_RUN_BENCHMARK") == "1", "set GSB_RUN_BENCHMARK=1")
class MillionSampleBenchmarkTests(unittest.TestCase):
    def test_million_samples_stream_in_seconds(self):
        series = ar1(1_000_000, 0.999, 909)
        chain = acd.ChainDiagnostics(max_lag=1023, acf_lags=16)
        started = time.perf_counter()
        for start in range(0, len(series), 10_000):
            chain.add_chunk(series[start : start + 10_000])
        result = chain.result()
        elapsed = time.perf_counter() - started
        assert_finite_positive_diagnostic(self, result)
        self.assertLess(elapsed, 10.0, f"million-sample run took {elapsed:.2f}s")
        print(f"\nmillion-sample streaming elapsed={elapsed:.3f}s ess={result.ess:.1f}")


if __name__ == "__main__":
    unittest.main(verbosity=2)
