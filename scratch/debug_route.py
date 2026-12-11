import os
import sys
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

mb = int(os.environ.get("NMB", "1"))
rule_count = int(os.environ.get("RULES", "5000"))
n = mb * 1024 * 1024
line = b"2026-12-12 03:00:00 INFO host-12 user=alice event=login code=200 path=/api/v1/users/12345 latency=12ms message=ok trace=0123456789abcdef\n"
line = line + b"x" * (256 - len(line))
data = line * (n // 256)
rules = [b"ev_%05d_[a-z]{%d}_[0-9]{%d}" % (i, 1 + i % 5, 1 + i % 7) for i in range(rule_count)]

go_calls = []
original_go = solution._native_regex_scan


def tracked_go(pattern, data):
    go_calls.append(pattern)
    return original_go(pattern, data)


solution._native_regex_scan = tracked_go
scanner = solution.BatchRegexScanner(rules)
t0 = time.perf_counter()
hits = scanner.scan(data)
print("elapsed", time.perf_counter() - t0, "hits", len(hits), "go_calls", len(go_calls))
print("first go", go_calls[:20])
print("infos", [(g.pattern, g.info.max_len, g.info.required, g.info.min_len) for g in scanner.groups[:5]])
