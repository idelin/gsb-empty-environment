import os
import re
import sys
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
sys.path.insert(0, ROOT)

import solution


def reference_scan(rules, data):
    expected = []
    for rule_id, pattern in enumerate(rules):
        compiled = pattern if hasattr(pattern, "finditer") else re.compile(pattern)
        for match in compiled.finditer(data):
            expected.append((rule_id, match.start(), match.end()))
    expected.sort(key=lambda hit: (hit[1], hit[0]))
    return expected


class ScannerSemanticsTests(unittest.TestCase):
    def assert_matches_reference(self, rules, data):
        expected = reference_scan(rules, data)
        actual = solution.scan_rules(rules, data)
        self.assertEqual(actual, expected)
        python_fallback = solution.scan_rules(rules, data, use_native=False)
        self.assertEqual(python_fallback, expected)

    def test_empty_rule_set(self):
        self.assertEqual(solution.scan_rules([], b"abc"), [])
        scanner = solution.BatchRegexScanner([])
        self.assertEqual(scanner.scan(b"abc"), [])

    def test_empty_data_and_empty_patterns(self):
        rules = [b"", b"a*", b"a?", b"x+"]
        self.assert_matches_reference(rules, b"")

    def test_basic_order_and_tuple_layout(self):
        rules = [b"bc", b"abc", b"a", b"b"]
        data = b"abc"
        result = solution.scan_rules(rules, data)
        self.assertEqual(
            result,
            [
                (1, 0, 3),
                (2, 0, 1),
                (0, 1, 3),
                (3, 1, 2),
            ],
        )
        self.assertEqual([hit[0] for hit in result], [1, 2, 0, 3])

    def test_overlap_zero_length_and_same_position_alternatives(self):
        rules = [b"a*", b"a?|b", b"[Caa]?|(b|c+[abc]{0,2})", b"", b"(?=a)"]
        data = b"abca"
        self.assert_matches_reference(rules, data)

    def test_binary_nul_and_high_bytes(self):
        rules = [b"\x00", b"[\x00-\xff]", b".", b"[^\x00]", b"\x80"]
        data = bytes([0, 1, 127, 128, 255, 65, 10])
        self.assert_matches_reference(rules, data)

    def test_classes_alternation_wildcard_and_quantifiers(self):
        rules = [
            b"error-[0-9]+",
            b"WARN.*timeout",
            rb"\d{4}-\d{2}-\d{2}",
            b"user=[a-z_]+",
            b"(?:ab|cd)",
            b"a{2,4}",
            b"a{2,4}?",
            b"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+",
        ]
        data = (
            b"error-12345 WARN slow timeout 2026-12-12 user=alice "
            b"ab cd aaaa aaa aa email=a.b@example.com\n"
        )
        self.assert_matches_reference(rules, data)

    def test_duplicate_rules_share_group_and_emit_all_ids(self):
        rules = [b"abc", b"abc", b"abc", b"x"]
        result = solution.scan_rules(rules, b"abcabc")
        self.assertEqual(
            result,
            [
                (0, 0, 3),
                (1, 0, 3),
                (2, 0, 3),
                (0, 3, 6),
                (1, 3, 6),
                (2, 3, 6),
            ],
        )

    def test_buffer_inputs(self):
        rules = [b"abc"]
        expected = [(0, 0, 3)]
        self.assertEqual(solution.scan_rules(rules, bytearray(b"abc")), expected)
        self.assertEqual(solution.scan_rules(rules, memoryview(b"abc")), expected)

    def test_scoped_inline_flags_use_exact_python_semantics(self):
        rules = [b"(?i:error)", b"(?im:^ERROR)", b"(?s:a.b)"]
        data = b"ERROR\nerror\nError\na\nb"
        self.assert_matches_reference(rules, data)

    def test_reused_scanner_does_not_accumulate_results(self):
        scanner = solution.BatchRegexScanner([b"a+", b"b"])
        first = scanner.scan(b"aaa b")
        second = scanner.scan(b"aa bb")
        self.assertEqual(first, [(0, 0, 3), (1, 4, 5)])
        self.assertEqual(
            second,
            [(0, 0, 2), (1, 3, 4), (1, 4, 5)],
        )

    def test_adversarial_missing_terminator_is_fast_and_exact(self):
        data = b"a" * 200_000 + b"!"
        rules = [
            b"(a+)+b",
            b"(a|aa)+b",
            b"(a*)*b",
            b"a+",
        ]
        import time

        started = time.perf_counter()
        actual = solution.scan_rules(rules, data)
        elapsed = time.perf_counter() - started
        self.assertEqual(actual, [(3, 0, 200_000)])
        self.assertLess(elapsed, 5.0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
