import os
import sys
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

mb = int(os.environ.get("NMB", "20"))
suffix = os.environ.get("SUFFIX", "!").encode()
n = mb * 1024 * 1024
data = b"a" * n + suffix
rules = [
    b"(a+)+b",
    b"(a|aa)+b",
    b"(a*)*b",
    b"(a+)+$",
    b"^(a+)+!",
    b"(a+)+!",
    b"(a+)+",
    b"(a|a)*",
]
for pattern in rules:
    start = time.perf_counter()
    hits = solution._native_regex_scan(pattern, data)
    elapsed = time.perf_counter() - start
    print(pattern, "elapsed", round(elapsed, 3), "hits", hits[:5], "count", len(hits or []), flush=True)
