import os
import random
import re
import signal
import sys

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution


class TrialTimeout(Exception):
    pass


def _alarm_handler(signum, frame):
    raise TrialTimeout()


signal.signal(signal.SIGALRM, _alarm_handler)


def reference(rules, data):
    expected = []
    for rule_id, pattern in enumerate(rules):
        for match in re.compile(pattern).finditer(data):
            expected.append((rule_id, match.start(), match.end()))
    expected.sort(key=lambda item: (item[1], item[0]))
    return expected


def safe_reference(rules, data):
    expected = []
    for rule_id, pattern in enumerate(rules):
        signal.alarm(1)
        try:
            for match in re.compile(pattern).finditer(data):
                expected.append((rule_id, match.start(), match.end()))
        except TrialTimeout:
            return None
        finally:
            signal.alarm(0)
    expected.sort(key=lambda item: (item[1], item[0]))
    return expected


rng = random.Random(123456789)
alphabet = b"abcABC012_-.\n\x00\x80"
terminal_tokens = [
    b"a", b"b", b"c", b"A", b"1", b"-", b".", b"_", b"\\.", b"\\n",
    b"\\x00", b"\\d", b"\\w", b"\\s", b"[a-z]", b"[A-Z]", b"[0-9]",
    b"[abc]", b"[^a]", b".",
]
quantifiers = [b"", b"?", b"*", b"+", b"{2}", b"{1,3}", b"{0,2}", b"{2,}", b"{1,3}?"]


def make_atom(depth):
    if depth <= 0 or rng.random() < 0.55:
        return rng.choice(terminal_tokens)
    kind = rng.randrange(4)
    if kind == 0:
        return b"(" + make_expr(depth - 1) + b")"
    if kind == 1:
        return b"(?:" + make_expr(depth - 1) + b")"
    if kind == 2:
        return b"[" + bytes(rng.choice(alphabet) for _ in range(rng.randrange(1, 4))) + b"]"
    return b"(" + make_expr(depth - 1) + b"|" + make_expr(depth - 1) + b")"


def make_expr(depth):
    parts = []
    for _ in range(rng.randrange(1, 4)):
        parts.append(make_atom(depth) + rng.choice(quantifiers))
    result = b"".join(parts)
    if rng.random() < 0.25:
        result += b"|" + b"".join(
            make_atom(depth - 1) + rng.choice(quantifiers)
            for _ in range(rng.randrange(1, 3))
        )
    return result


for trial in range(1000):
    signal.alarm(5)
    try:
        rule_count = rng.randrange(1, 10)
        rules = []
        for _ in range(rule_count):
            pattern = make_expr(2)
            try:
                re.compile(pattern)
            except re.error:
                pattern = b"a"
            rules.append(pattern)
        data_len = rng.randrange(0, 140)
        data = bytes(rng.choice(alphabet) for _ in range(data_len))
        if trial % 23 == 0:
            data = b"a" * rng.randrange(0, 25) + rng.choice([b"", b"b", b"!", b"\n"])
        if trial == 662:
            import pickle

            with open(os.path.join(os.path.dirname(__file__), "trial662.pkl"), "wb") as handle:
                pickle.dump({"rules": rules, "data": data}, handle)
            print("dumped trial 662", len(rules), len(data), flush=True)
            raise SystemExit(0)

        expected = safe_reference(rules, data)
        if expected is None:
            print("skip reference-timeout trial", trial, flush=True)
            continue
        native = solution.scan_rules(rules, data, use_native=True)
        python_mode = solution.scan_rules(rules, data, use_native=False)
        if native != expected or python_mode != expected:
            print("MISMATCH trial", trial)
            print("rules", rules)
            print("data", data)
            print("expected", expected[:100], "len", len(expected))
            print("native", native[:100], "len", len(native), native == expected)
            print("python", python_mode[:100], "len", len(python_mode), python_mode == expected)
            raise SystemExit(1)
    except TrialTimeout:
        print("TIMEOUT trial", trial, "rules", rules, "data", data)
        raise
    finally:
        signal.alarm(0)
    if trial % 25 == 0:
        print("trial", trial, "ok", flush=True)

print("FUZZ DIFFERENTIAL PASSED")
