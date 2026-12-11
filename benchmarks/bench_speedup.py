import os
import re
import sys
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

mb = int(os.environ.get("NMB", "1"))
rule_count = int(os.environ.get("RULES", "5000"))
n = mb * 1024 * 1024
line = (
    b"2026-12-12 03:00:00 INFO host-12 user=alice event=login "
    b"code=200 path=/api/v1/users/12345 latency=12ms "
    b"message=ok trace=0123456789abcdef\n"
)
line = line + b"x" * (256 - len(line))
data = line * (n // 256)
rules = [b"ev_%05d_[a-z]{%d}_[0-9]{%d}" % (i, 1 + i % 5, 1 + i % 7) for i in range(rule_count)]

t0 = time.perf_counter()
scanner = solution.BatchRegexScanner(rules)
compile_ours = time.perf_counter() - t0
t0 = time.perf_counter()
ours = scanner.scan(data)
scan_ours = time.perf_counter() - t0

t0 = time.perf_counter()
baseline_hits = 0
for pattern in rules:
    rx = re.compile(pattern)
    baseline_hits += sum(1 for _ in rx.finditer(data))
baseline_total = time.perf_counter() - t0

print("data_mb", mb, "rules", rule_count, "hits", len(ours), baseline_hits)
print("our_compile", compile_ours, "our_scan", scan_ours)
print("baseline_compile_and_scan", baseline_total)
print("speedup_scan_vs_baseline_total", baseline_total / scan_ours)
print("speedup_end_to_end", baseline_total / (compile_ours + scan_ours))
