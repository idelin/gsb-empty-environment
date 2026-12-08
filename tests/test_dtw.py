"""Contract and equivalence tests for mc_dtw.

Runs under both ``unittest`` and ``pytest``.  The native-extension tests
skip when ``mc_dtw._native`` is not built; ``verify.py`` and ``conftest.py``
build it in-place first.
"""
from __future__ import annotations

import math
import random
import unittest

import mc_dtw
from mc_dtw import reference as ref
from mc_dtw.reference import dtw_pair_reference

try:
    import numpy as np

    HAS_NUMPY = True
except ImportError:  # pragma: no cover
    HAS_NUMPY = False


def close_cost(actual: float, expected: float, rel: float = 1e-10,
               abs_tol: float = 1e-9) -> bool:
    if math.isnan(expected):
        return math.isnan(actual)
    if math.isinf(expected):
        return math.isinf(actual) and math.copysign(1, actual) == math.copysign(1, expected)
    return math.isclose(actual, expected, rel_tol=rel, abs_tol=abs_tol)


def path_cost(sequence_a, sequence_b, path, channels):
    total = 0.0
    for i, j in path:
        for c in range(channels):
            total += abs(float(sequence_a[i][c]) - float(sequence_b[j][c]))
    return total


class TestReferenceContract(unittest.TestCase):
    def test_single_cell_l1(self):
        result = dtw_pair_reference([[3.0]], [[5.0]])
        self.assertEqual(result.cost, 2.0)
        self.assertEqual(result.path, ((0, 0),))
        self.assertFalse(result.truncated)

    def test_identical_sequence_uses_diagonal(self):
        a = [[0.0, 1.0], [2.0, 3.0], [4.0, 5.0]]
        result = dtw_pair_reference(a, a, window=5)
        self.assertEqual(result.cost, 0.0)
        self.assertEqual(result.path, ((0, 0), (1, 1), (2, 2)))

    def test_first_row_reuses_a_frame(self):
        a = [[0.0]]
        b = [[0.0], [1.0], [2.0]]
        result = dtw_pair_reference(a, b, window=3)
        self.assertEqual(result.cost, 3.0)
        self.assertEqual(result.path, ((0, 0), (0, 1), (0, 2)))

    def test_tie_priority_diagonal_before_left(self):
        # Two optimal paths of cost 1; the diagonal-priority path wins.
        a = [[0.0], [0.0]]
        b = [[0.0], [1.0]]
        result = dtw_pair_reference(a, b, window=2)
        self.assertEqual(result.cost, 1.0)
        self.assertEqual(result.path, ((0, 0), (1, 1)))

    def test_tie_priority_order_is_fixed(self):
        # All-zero grid: every tie resolves to the diagonal predecessor,
        # with the length gap absorbed by an early A-only step under the
        # fixed diag -> up -> left priority.
        a = [[0.0] for _ in range(5)]
        b = [[0.0] for _ in range(4)]
        result = dtw_pair_reference(a, b, window=1)
        self.assertEqual(
            result.path,
            ((0, 0), (1, 0), (2, 1), (3, 2), (4, 3)),
        )
        self.assertEqual(result.cost, 0.0)

    def test_window_none_covers_full_grid(self):
        a = [[float(i)] for i in range(6)]
        b = [[float(i)] for i in range(3)]
        result = dtw_pair_reference(a, b)
        # Values 0,1,2 match on the diagonal; suffix A frames 3,4,5 are
        # reused against B frame 2 at costs 1+2+3 = 6.
        self.assertEqual(result.cost, 6.0)
        self.assertEqual(
            result.path,
            ((0, 0), (1, 1), (2, 2), (3, 2), (4, 2), (5, 2)),
        )
        self.assertEqual(result.path[0], (0, 0))
        self.assertEqual(result.path[-1], (5, 2))

    def test_window_reachability_error(self):
        a = [[0.0] for _ in range(5)]
        b = [[0.0] for _ in range(2)]
        with self.assertRaises(ValueError):
            dtw_pair_reference(a, b, window=2)  # gap is 3
        dtw_pair_reference(a, b, window=3)  # exactly reachable

    def test_zero_length_error(self):
        with self.assertRaises(ValueError):
            dtw_pair_reference([], [[1.0]])
        with self.assertRaises(ValueError):
            dtw_pair_reference([[1.0]], [])

    def test_channel_mismatch_error(self):
        with self.assertRaises(ValueError):
            dtw_pair_reference([[0.0, 1.0]], [[0.0]])

    def test_invalid_window(self):
        with self.assertRaises(ValueError):
            dtw_pair_reference([[0.0]], [[0.0]], window=-1)
        with self.assertRaises(TypeError):
            dtw_pair_reference([[0.0]], [[0.0]], window=True)  # type: ignore[arg-type]

    def test_nan_propagation(self):
        a = [[float("nan")], [1.0]]
        b = [[0.0], [1.0]]
        result = dtw_pair_reference(a, b, window=5)
        self.assertTrue(math.isnan(result.cost))

    def test_inf_propagation(self):
        a = [[float("inf")], [1.0]]
        b = [[0.0], [1.0]]
        result = dtw_pair_reference(a, b, window=5)
        self.assertTrue(math.isinf(result.cost) and result.cost > 0)
        self.assertFalse(result.truncated)

    def test_inf_minus_inf_is_nan(self):
        a = [[float("inf")]]
        b = [[float("inf")]]
        result = dtw_pair_reference(a, b)
        self.assertTrue(math.isnan(result.cost))

    def test_cutoff_truncation(self):
        a = [[100.0], [100.0], [100.0]]
        b = [[0.0], [0.0], [0.0]]
        result = dtw_pair_reference(a, b, window=5, cutoff=10.0)
        self.assertTrue(math.isinf(result.cost))
        self.assertTrue(result.truncated)
        self.assertIsNone(result.path)

    def test_cutoff_is_inclusive(self):
        # Exact cost is 2.0 == cutoff 2.0 -> not truncated.
        a = [[3.0]]
        b = [[5.0]]
        result = dtw_pair_reference(a, b, cutoff=2.0)
        self.assertEqual(result.cost, 2.0)
        self.assertFalse(result.truncated)
        self.assertIsNotNone(result.path)

    def test_path_cost_matches_returned_cost(self):
        rng = random.Random(7)
        for _ in range(100):
            channels = rng.randint(1, 4)
            na = rng.randint(1, 12)
            nb = rng.randint(1, 12)
            a = [[rng.uniform(-3, 3) for _ in range(channels)]
                 for _ in range(na)]
            b = [[rng.uniform(-3, 3) for _ in range(channels)]
                 for _ in range(nb)]
            w = max(na, nb) - 1
            result = dtw_pair_reference(a, b, window=w)
            self.assertIsNotNone(result.path)
            recomputed = path_cost(a, b, result.path, channels)
            self.assertTrue(close_cost(recomputed, result.cost),
                            (recomputed, result.cost))
            # Path starts at the first frame pair and ends at the last.
            self.assertEqual(result.path[0], (0, 0))
            self.assertEqual(result.path[-1], (na - 1, nb - 1))
            # Monotone steps.
            for (pi, pj), (qi, qj) in zip(result.path, result.path[1:]):
                self.assertIn((qi - pi, qj - pj),
                              ((1, 0), (0, 1), (1, 1)))

    def test_cost_symmetric(self):
        rng = random.Random(11)
        for _ in range(50):
            channels = rng.randint(1, 3)
            a = [[rng.uniform(-2, 2) for _ in range(channels)]
                 for _ in range(rng.randint(1, 10))]
            b = [[rng.uniform(-2, 2) for _ in range(channels)]
                 for _ in range(rng.randint(1, 10))]
            wa = ref.resolve_window(None, len(a), len(b))
            cost_ab = dtw_pair_reference(a, b, window=wa).cost
            cost_ba = dtw_pair_reference(b, a, window=wa).cost
            self.assertTrue(close_cost(cost_ab, cost_ba))


@unittest.skipUnless(mc_dtw.native_available(),
                     "mc_dtw._native extension is not built")
class TestNativeEquivalence(unittest.TestCase):
    def test_native_matches_reference_hand_cases(self):
        cases = [
            ([[3.0]], [[5.0]], None, None),
            ([[0.0, 1.0], [2.0, 3.0]], [[0.0, 1.0], [2.0, 3.0]], 5, None),
            ([[0.0]], [[0.0], [1.0], [2.0]], 3, None),
            ([[0.0], [0.0]], [[0.0], [1.0]], 2, None),
        ]
        for a, b, window, cutoff in cases:
            expected = dtw_pair_reference(
                a, b, window=window, cutoff=cutoff
            )
            actual = mc_dtw.dtw_pair(
                a, b, window=window, cutoff=cutoff
            )
            self.assertTrue(close_cost(actual.cost, expected.cost),
                            (actual.cost, expected.cost))
            self.assertEqual(actual.path, expected.path)
            self.assertEqual(actual.truncated, expected.truncated)

    def test_native_random_equivalence_lists(self):
        rng = random.Random(20261209)
        for trial in range(400):
            channels = rng.randint(1, 5)
            na = rng.randint(1, 26)
            nb = rng.randint(1, 26)
            mode = rng.randrange(4)
            if mode == 0:
                window = 0
            elif mode == 1:
                window = abs(na - nb)
            elif mode == 2:
                window = rng.randint(0, 12)
            else:
                window = rng.randint(0, max(na, nb) - 1)
            if window < abs(na - nb):
                continue
            cutoff_mode = rng.randrange(4)
            if cutoff_mode == 0:
                cutoff = None
            elif cutoff_mode == 1:
                cutoff = 0.0
            elif cutoff_mode == 2:
                cutoff = rng.uniform(0.0, 40.0)
            else:
                cutoff = rng.uniform(0.0, 300.0)

            def make_rows(length):
                rows = []
                for _ in range(length):
                    row = []
                    for _ in range(channels):
                        kind = rng.randrange(10)
                        if kind == 0:
                            row.append(float("nan"))
                        elif kind == 1:
                            row.append(float("inf") if rng.random() < 0.5
                                       else float("-inf"))
                        elif kind == 2:
                            row.append(float(rng.randint(-8, 8)))
                        else:
                            row.append(rng.uniform(-4.0, 4.0))
                    rows.append(row)
                return rows

            a = make_rows(na)
            b = make_rows(nb)
            expected = dtw_pair_reference(
                a, b, window=window, cutoff=cutoff
            )
            actual = mc_dtw.dtw_pair(
                a, b, window=window, cutoff=cutoff
            )
            self.assertEqual(actual.truncated, expected.truncated,
                             f"trial {trial} trunc mismatch")
            self.assertTrue(close_cost(actual.cost, expected.cost),
                           f"trial {trial}: native={actual.cost!r} "
                           f"ref={expected.cost!r} w={window} "
                           f"cut={cutoff}")
            if expected.path is not None and actual.path is not None:
                self.assertEqual(actual.path, expected.path,
                                 f"trial {trial} path mismatch "
                                 f"w={window} cut={cutoff}")

    def test_native_validation_errors(self):
        with self.assertRaises(ValueError):
            mc_dtw.dtw_pair([], [[1.0]])
        with self.assertRaises(ValueError):
            mc_dtw.dtw_pair([[0.0]], [[0.0, 1.0]])
        with self.assertRaises(ValueError):
            mc_dtw.dtw_pair([[0.0] for _ in range(5)],
                            [[0.0] for _ in range(2)], window=2)
        with self.assertRaises(ValueError):
            mc_dtw.dtw_pair([[0.0]], [[0.0]], window=-1)

    def test_dtw_path_raises_on_truncation(self):
        with self.assertRaises(mc_dtw.DTWTruncatedError):
            mc_dtw.dtw_path([[100.0] * 2 for _ in range(3)],
                            [[0.0] * 2 for _ in range(3)],
                            window=5, cutoff=1.0)

    def test_batch_matches_individual_pairs(self):
        rng = random.Random(99)
        sequences = [
            [[rng.uniform(-1, 1) for _ in range(3)]
             for _ in range(rng.randint(4, 12))]
            for _ in range(6)
        ]
        window = 12
        result = mc_dtw.pairwise_distances(
            sequences, window=window, cutoff=None, threads=1
        )
        self.assertEqual(result.n, 6)
        self.assertEqual(result.channels, 3)
        for i in range(6):
            self.assertAlmostEqual(result.costs[i][i], 0.0, places=10)
            for j in range(6):
                single = mc_dtw.dtw_distance(
                    sequences[i], sequences[j], window=window
                )
                self.assertTrue(close_cost(result.costs[i][j], single))
                self.assertAlmostEqual(
                    result.costs[i][j], result.costs[j][i], places=12
                )

    def test_batch_paths_match_direct_calls(self):
        sequences = [
            [[0.0], [1.0], [2.0]],
            [[0.0], [1.5], [2.5]],
            [[0.0], [2.0]],
        ]
        result = mc_dtw.pairwise_distances(
            sequences, window=4, return_paths=True, threads=1
        )
        self.assertIsNotNone(result.paths)
        for i in range(3):
            for j in range(3):
                direct = mc_dtw.dtw_pair(
                    sequences[i], sequences[j], window=4
                )
                self.assertEqual(result.paths[i][j], direct.path)
                self.assertTrue(close_cost(result.costs[i][j], direct.cost))

    def test_batch_threads_agree(self):
        rng = random.Random(5)
        sequences = [
            [[rng.uniform(-1, 1) for _ in range(4)]
             for _ in range(rng.randint(8, 20))]
            for _ in range(12)
        ]
        window = 16
        one = mc_dtw.pairwise_distances(sequences, window=window, threads=1)
        many = mc_dtw.pairwise_distances(sequences, window=window, threads=4)
        for i in range(12):
            for j in range(12):
                self.assertTrue(
                    close_cost(one.costs[i][j], many.costs[i][j]),
                    (i, j, one.costs[i][j], many.costs[i][j]),
                )
                self.assertEqual(one.truncated[i][j], many.truncated[i][j])

    def test_batch_window_gap_validation(self):
        sequences = [
            [[0.0] for _ in range(10)],
            [[0.0] for _ in range(4)],
        ]
        with self.assertRaises(ValueError):
            mc_dtw.pairwise_distances(sequences, window=3)
        result = mc_dtw.pairwise_distances(sequences, window=6)
        self.assertEqual(len(result.costs), 2)

    @unittest.skipUnless(HAS_NUMPY, "NumPy not installed")
    def test_numpy_zero_copy_and_dtypes(self):
        rng = np.random.default_rng(3)
        a = np.ascontiguousarray(rng.normal(size=(40, 8)), dtype=np.float64)
        b = np.ascontiguousarray(rng.normal(size=(37, 8)), dtype=np.float64)
        result = mc_dtw.dtw_pair(a, b, window=10)
        expected = dtw_pair_reference(a, b, window=10)
        self.assertTrue(close_cost(result.cost, expected.cost),
                        (result.cost, expected.cost))
        self.assertEqual(result.path, expected.path)

        # Fortran-ordered (non-C-contiguous) input is normalized by the API.
        a_f = np.asfortranarray(rng.normal(size=(20, 4)))
        b_f = np.asfortranarray(rng.normal(size=(22, 4)))
        result_f = mc_dtw.dtw_pair(a_f, b_f, window=4)
        self.assertGreater(result_f.cost, 0.0)

        # float32 buffers exercise the f32 kernel path.
        a32 = rng.normal(size=(16, 4)).astype(np.float32)
        b32 = rng.normal(size=(18, 4)).astype(np.float32)
        result32 = mc_dtw.dtw_pair(a32, b32, window=4)
        expected32 = dtw_pair_reference(
            a32.astype(np.float64), b32.astype(np.float64), window=4
        )
        self.assertTrue(close_cost(result32.cost, expected32.cost,
                                    rel=1e-9, abs_tol=1e-7))

    @unittest.skipUnless(HAS_NUMPY, "NumPy not installed")
    def test_numpy_reference_matches_native(self):
        from mc_dtw.numpy_ref import dtw_pair_numpy

        rng = np.random.default_rng(2024)
        for trial in range(60):
            channels = int(rng.integers(1, 6))
            na = int(rng.integers(1, 40))
            nb = int(rng.integers(1, 40))
            w = int(rng.integers(max(0, abs(na - nb)), max(na, nb) + 1))
            a = rng.normal(size=(na, channels))
            b = rng.normal(size=(nb, channels))
            native = mc_dtw.dtw_distance(a, b, window=w)
            numpy_cost, numpy_trunc = dtw_pair_numpy(a, b, window=w)
            self.assertFalse(numpy_trunc)
            self.assertTrue(close_cost(native, numpy_cost, rel=1e-9,
                                      abs_tol=1e-7),
                            (trial, native, numpy_cost))


if __name__ == "__main__":
    unittest.main(verbosity=2)
