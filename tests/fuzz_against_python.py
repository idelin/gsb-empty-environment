#!/usr/bin/env python3
"""Differential fuzzing for the PikeVM library against Python's re module.

This script is a development aid, not a CTest test. It invokes the CLI built by
CMake (or $PIKE_CLI) and compares leftmost-first spans and capture offsets.
"""

import os
import random
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CLI = Path(os.environ.get("PIKE_CLI", ROOT / "build" / "pike_regex_cli"))

BASE_ATOMS = [
    "a", "b", "c", "0", " ",
    "[a-c]", "[^b]", "[0-9]", "[a-z_]", "[ ^]",
    ".", "\\d", "\\D", "\\w", "\\W", "\\s", "\\S",
    "^", "$",
]
QUANTIFIERS = ["*", "+", "?", "{1,2}", "{0,2}", "{2,3}", "{1,}", "{0,3}"]
LAZY = ["", "?", ""]


def base_atom(depth: int) -> str:
    if depth <= 0 or random.random() < 0.55:
        return random.choice(BASE_ATOMS)
    if random.random() < 0.55:
        return "(" + expression(depth - 1) + ")"
    return "(?:" + expression(depth - 1) + ")"


def quantified(depth: int) -> str:
    atom = base_atom(depth - 1)
    quant = random.choice(QUANTIFIERS)
    lazy = random.choice(LAZY)
    return atom + quant + lazy


def expression(depth: int = 3) -> str:
    choice = random.random()
    if depth <= 0 or choice < 0.35:
        return base_atom(depth)
    if choice < 0.72:
        return quantified(depth)
    return "|".join(expression(depth - 1) for _ in range(random.randint(2, 3)))


def main() -> int:
    if not CLI.exists():
        print(f"CLI not found: {CLI}; build with cmake --build build", file=sys.stderr)
        return 2

    seed = int(os.environ.get("FUZZ_SEED", "20261203"))
    cases = int(os.environ.get("FUZZ_CASES", "900"))
    random.seed(seed)

    patterns = []
    for _ in range(cases):
        pattern = expression()
        if random.random() < 0.55:
            pattern = expression() + pattern
        if random.random() < 0.18:
            pattern = "^" + pattern + "$"
        patterns.append(pattern)
    patterns.extend([
        r"(a*)*", r"(a*)*b", r"(a*?)*b", r"(a*)*?b", r"(a*?)*", r"(a*)*?",
        r"(a+)+b", r"((a+))+", r"((a+)+)b", r"(a?){20}a{20}",
        r"([a-z]+)([0-9]+)", r"(a+?)(a+)", r"(a*?)(a*)", r"(a|ab)",
        r"[a-z]+", r"[^0-9]+", r"^[a-z]+$", r"a{2,4}", r"a{2,4}?",
    ])

    alphabet = ["a", "b", "c", "0", "1", "_", " ", "\t"]
    texts = ["".join(random.choice(alphabet) for _ in range(random.randint(0, 16)))
             for _ in range(260)]
    texts.extend(["", "aaa", "aaaa", "aaab", "aaaab", "abab", "abc123",
                 "a b c", "000", "___", "\t\t", "aaabbb"])

    checked = 0
    mismatches = 0
    our_errors = 0
    full_mode = os.environ.get("PIKE_FULL") == "1"
    for pattern in patterns:
        for text in random.sample(texts, min(3, len(texts))):
            checked += 1
            try:
                cli_args = [str(CLI), pattern, text]
                if full_mode:
                    cli_args.append("--full")
                proc = subprocess.run(cli_args, text=True,
                                      capture_output=True, timeout=10)
                ours = proc.stdout.strip()
            except subprocess.TimeoutExpired:
                print(f"TIMEOUT pattern={pattern!r} text={text!r}")
                return 2

            try:
                expected = re.fullmatch(pattern, text) if full_mode else re.search(pattern, text)
            except re.error:
                # The generator targets the supported subset; keep this guard for
                # Python-specific syntax such as possessive quantifiers.
                continue

            if ours.startswith("ERROR"):
                our_errors += 1
                print(f"OUR ERROR pattern={pattern!r}: {ours}")
                if our_errors > 8:
                    return 1
                continue

            if expected is None:
                if ours != "NOMATCH":
                    print(f"NO-MATCH MISMATCH pattern={pattern!r} text={text!r} ours={ours}")
                    mismatches += 1
                continue

            parts = ours.split()
            if len(parts) < 3 or parts[0] != "MATCH":
                print(f"BAD CLI OUTPUT pattern={pattern!r}: {ours!r} stderr={proc.stderr!r}")
                mismatches += 1
                continue

            ob, oe, group_count = map(int, parts[1:4])
            values = list(map(int, parts[4:]))
            expected_spans = [expected.span(0)] + [
                expected.span(i) for i in range(1, expected.re.groups + 1)
            ]
            if group_count != expected.re.groups:
                print(f"GROUP COUNT pattern={pattern!r} ours={group_count} "
                      f"python={expected.re.groups} output={ours}")
                mismatches += 1
                continue

            ours_spans = [(ob, oe)]
            ours_spans.extend((values[2 * i], values[2 * i + 1]) for i in range(group_count))
            if ours_spans != expected_spans:
                print(f"SPAN MISMATCH pattern={pattern!r} text={text!r}")
                print(f"  python: {expected_spans} {[expected.group(i) for i in range(expected.re.groups + 1)]}")
                print(f"  ours:   {ours_spans}")
                mismatches += 1

            if mismatches > 30:
                return 1

    print(f"checked={checked} mismatches={mismatches} our_errors={our_errors}")
    return 1 if mismatches or our_errors else 0


if __name__ == "__main__":
    sys.exit(main())
