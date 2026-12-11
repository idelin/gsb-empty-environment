import os
import resource
import sys
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

mb = int(os.environ.get("NMB", "500"))
rule_count = int(os.environ.get("RULES", "5000"))
n = mb * 1024 * 1024
line = (
    b"2026-12-12 03:00:00 INFO host-12 user=alice event=login "
    b"code=200 path=/api/v1/users/12345 latency=12ms "
    b"message=ok trace=0123456789abcdef\n"
)
line = line + b"x" * (256 - len(line))
assert len(line) == 256
data = line * (n // 256)
assert len(data) == n

rules = []
for i in range(rule_count):
    rules.append(
        b"ev_%05d_[a-z]{%d}_[0-9]{%d}" % (i, 1 + i % 5, 1 + i % 7)
    )

t0 = time.perf_counter()
scanner = solution.BatchRegexScanner(rules)
compile_elapsed = time.perf_counter() - t0
print("compile_rules", compile_elapsed, "groups", len(scanner.groups), flush=True)

t0 = time.perf_counter()
hits = scanner.scan(data)
elapsed = time.perf_counter() - t0
rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
print("scan_elapsed", elapsed, "hits", len(hits), flush=True)
print("throughput_mb_s", n / elapsed / 1e6, "aggregate_rule_gb_s", n * rule_count / elapsed / 1e9, flush=True)
print("max_rss_mb", rss / (1024 * 1024) if sys.platform == "darwin" else rss / 1024, flush=True)
