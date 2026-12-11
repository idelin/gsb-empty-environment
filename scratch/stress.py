import gc
import os
import resource
import sys
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

rule_count = 5000
mb = int(os.environ.get("NMB", "10"))
n = mb * 1024 * 1024
line = b"2026-12-12 INFO host=1 user=alice event=login code=200 path=/api/v1/users/12345 trace=0123456789abcdef\n"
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

scanner = solution.BatchRegexScanner(rules)
for iteration in range(30):
    hits = scanner.scan(data)
    assert len(hits) == rule_count, (iteration, len(hits))
    assert hits[0][0] == 0 and hits[-1][0] == rule_count - 1
    if iteration % 10 == 0:
        gc.collect()

for iteration in range(5):
    hits = solution.scan_rules(rules, data)
    assert len(hits) == rule_count

rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
print("stress ok iterations=35 hits_per_scan=5000 max_rss_mb", rss / (1024 * 1024))
