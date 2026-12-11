import os
import resource
import sys
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

mb = int(os.environ.get("NMB", "50"))
rule_count = int(os.environ.get("RULES", "5000"))
n = mb * 1024 * 1024
line = (
    b"2026-12-12 03:00:00 INFO host-12 user=alice event=login "
    b"code=200 path=/api/v1/users/12345 latency=12ms "
    b"message=ok trace=0123456789abcdef\n"
)
line = line + b"x" * (256 - len(line))

rules = []
tokens = []
for i in range(rule_count):
    letters = 1 + i % 5
    digits = 1 + i % 7
    letter_part = bytes(97 + ((i * 13 + j * 7) % 26) for j in range(letters))
    digit_part = bytes(48 + ((i * 17 + j * 3) % 10) for j in range(digits))
    token = b"ev_%05d_%s_%s" % (i, letter_part, digit_part)
    tokens.append(token)
    rules.append(b"ev_%05d_[a-z]{%d}_[0-9]{%d}" % (i, letters, digits))

block = b"\n".join(tokens) + b"\n"
prefix_length = n - len(block)
prefix = line * (prefix_length // len(line))
data = prefix + b"z" * (prefix_length - len(prefix)) + block
assert len(data) == n

scanner = solution.BatchRegexScanner(rules)
t0 = time.perf_counter()
hits = scanner.scan(data)
elapsed = time.perf_counter() - t0
rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
print("data_mb", n / 1e6, "block_kb", len(block) / 1024, "elapsed", elapsed, "hits", len(hits))
print("first", hits[:5], "last", hits[-5:])
print("throughput_mb_s", n / elapsed / 1e6, "max_rss_mb", rss / (1024 * 1024))
assert len(hits) == rule_count
