import os
import pickle
import re
import signal
import sys

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

with open(os.path.join(os.path.dirname(__file__), "trial662.pkl"), "rb") as handle:
    sample = pickle.load(handle)
rules = sample["rules"]
data = sample["data"]
print("data", data)


class Timeout(Exception):
    pass


def handler(signum, frame):
    raise Timeout()


signal.signal(signal.SIGALRM, handler)
reference_by_rule = []
for rule_id, pattern in enumerate(rules):
    signal.alarm(3)
    try:
        hits = [(m.start(), m.end()) for m in re.compile(pattern).finditer(data)]
    except Timeout:
        hits = "TIMEOUT"
    finally:
        signal.alarm(0)
    reference_by_rule.append(hits)
    print("REF", rule_id, pattern, "=>", hits if hits == "TIMEOUT" else len(hits))

go_calls = []
original_go = solution._native_regex_scan


def tracked_go(pattern, payload):
    result = original_go(pattern, payload)
    go_calls.append((pattern, result))
    return result


solution._native_regex_scan = tracked_go
native = solution.scan_rules(rules, data, use_native=True)
solution._native_regex_scan = original_go
python_mode = solution.scan_rules(rules, data, use_native=False)

native_by_rule = [[] for _ in rules]
python_by_rule = [[] for _ in rules]
for rule_id, start, end in native:
    native_by_rule[rule_id].append((start, end))
for rule_id, start, end in python_mode:
    python_by_rule[rule_id].append((start, end))

scanner = solution.BatchRegexScanner(rules)
for group_id, group in enumerate(scanner.groups):
    print(
        "GROUP", group_id, "ids", group.rule_ids, "risk", group.info.catastrophic_risk,
        "min", group.info.min_len, "max", group.info.max_len, "req", group.info.required,
        "compatible", scanner._native_regex_compatible(group, data),
        "pattern", group.pattern,
    )

print("GO CALLS")
for pattern, result in go_calls:
    print(pattern, "=>", result)

for rule_id in range(len(rules)):
    ref = reference_by_rule[rule_id]
    print("RULE", rule_id, "match_ref", native_by_rule[rule_id] == ref if isinstance(ref, list) else "?",
          "match_py", python_by_rule[rule_id] == ref if isinstance(ref, list) else "?")
    if isinstance(ref, list) and native_by_rule[rule_id] != ref:
        print("  REF", ref)
        print("  NAT", native_by_rule[rule_id])
        print("  PY ", python_by_rule[rule_id])
