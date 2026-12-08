from __future__ import annotations

from array import array
import random
import unittest

from suffix_array import NATIVE_AVAILABLE, ReferenceSuffixArray, SuffixArray


def reference_repeat(tokens, minimum):
    reference = ReferenceSuffixArray(tokens)
    return reference.maximal_repeat(minimum)


class SuffixArraySemanticsTests(unittest.TestCase):
    def assert_matches_reference(self, tokens, patterns):
        native = SuffixArray(tokens)
        reference = ReferenceSuffixArray(tokens)
        self.assertEqual(native.suffix_array, reference.suffix_array)
        self.assertEqual(native.lcp, reference.lcp)
        self.assertEqual(
            native.substring_counts(patterns),
            reference.substring_counts(patterns),
        )
        self.assertEqual(
            native.substring_offsets_batch(patterns),
            reference.substring_offsets_batch(patterns),
        )
        for minimum in (1, 2, 4, 8, 100):
            self.assertEqual(
                native.maximal_repeat(minimum),
                reference.maximal_repeat(minimum),
            )
            self.assertEqual(
                native.maximal_repeat_pair(minimum),
                reference.maximal_repeat_pair(minimum),
            )

    def test_random_equivalence(self) -> None:
        random_source = random.Random(20261209)
        for length in (0, 1, 2, 3, 7, 32, 257, 1024):
            for alphabet in (1, 2, 5, 1000):
                tokens = [
                    random_source.randrange(alphabet) for _ in range(length)
                ]
                patterns = []
                for _ in range(64):
                    width = random_source.randrange(0, min(9, length + 2))
                    start = random_source.randrange(0, max(1, length - width + 1))
                    patterns.append(tokens[start : start + width])
                self.assert_matches_reference(tokens, patterns)

    def test_strided_buffer_view(self) -> None:
        backing = array("i", [7, 99, 8, 88, 7, 77, 9, 66, 7, 55, 8, 44])
        tokens = memoryview(backing)[::2]
        self.assert_matches_reference(list(tokens), [[7, 8], [7], [8, 7]])
        native = SuffixArray(tokens)
        reference = ReferenceSuffixArray(list(tokens))
        self.assertEqual(native.suffix_array, reference.suffix_array)
        self.assertEqual(native.lcp, reference.lcp)
        self.assertEqual(native.substring_offsets([7, 8]), [0, 4])

        reversed_view = memoryview(backing)[::-1]
        reversed_native = SuffixArray(reversed_view)
        reversed_reference = ReferenceSuffixArray(list(reversed_view))
        self.assertEqual(
            reversed_native.suffix_array, reversed_reference.suffix_array
        )
        self.assertEqual(reversed_native.lcp, reversed_reference.lcp)

    @unittest.skipUnless(NATIVE_AVAILABLE, "native backend is not available")
    def test_all_equal_and_single_vocabulary(self) -> None:
        tokens = [4] * 200000
        native = SuffixArray(array("i", tokens))
        self.assertEqual(native.substring_count([4]), 200000)
        self.assertEqual(native.maximal_repeat(), (0, 199999))
        self.assertEqual(native.maximal_repeat_pair(), (0, 1, 199999))
        self.assertEqual(
            native.substring_offsets([4, 4])[-1],
            199998,
        )

    def test_empty_and_one_token(self) -> None:
        empty = SuffixArray([])
        self.assertEqual(empty.length, 0)
        self.assertEqual(empty.suffix_array, [])
        self.assertEqual(empty.lcp, [])
        self.assertEqual(empty.substring_count([1]), 0)
        self.assertEqual(empty.substring_offsets([1]), [])
        self.assertIsNone(empty.maximal_repeat())

        single = SuffixArray([123])
        self.assertEqual(single.suffix_array, [0])
        self.assertEqual(single.lcp, [0])
        self.assertEqual(single.substring_count([123]), 1)
        self.assertEqual(single.substring_offsets([123]), [0])
        self.assertIsNone(single.maximal_repeat())

    def test_empty_substring_has_no_occurrence(self) -> None:
        index = SuffixArray([1, 2, 3])
        self.assertEqual(index.substring_count([]), 0)
        self.assertEqual(index.substring_offsets([]), [])

    def test_rejects_wide_integer_dtype(self) -> None:
        with self.assertRaises(TypeError):
            SuffixArray(array("q", [1, 2, 3]))

    def test_rejects_out_of_range_python_values(self) -> None:
        with self.assertRaises(OverflowError):
            SuffixArray([1, 1 << 40])
        with self.assertRaises(OverflowError):
            SuffixArray([-1, 1 << 31])
        index = SuffixArray([1, 2, 3])
        with self.assertRaises(OverflowError):
            index.substring_count([-1])

    def test_signed_tokens(self) -> None:
        tokens = [-3, -3, 1, -3, -3, 1]
        self.assert_matches_reference(tokens, [[-3, -3], [-3], []])

    def test_batch_aliases(self) -> None:
        index = SuffixArray([1, 2, 1, 2, 1, 2])
        self.assertEqual(index.SubstringCount([1, 2]), 3)
        self.assertEqual(index.SubstringPositions([1, 2]), [0, 2, 4])
        self.assertEqual(index.SubstringCounts([[1, 2], [2, 1]]), [3, 2])
        self.assertEqual(index.count([1]), 3)


if __name__ == "__main__":
    unittest.main()
