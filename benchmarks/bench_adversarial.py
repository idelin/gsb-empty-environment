import os
import resource
import sys
import time

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

mb = int(os.environ.get("NMB", "100"))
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
]
start = time.perf_counter()
hits = solution.scan_rules(rules, data)
elapsed = time.perf_counter() - start
rss = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
print("data_mb", len(data) / 1e6, "suffix", suffix)
print("elapsed", elapsed, "hits", hits[:20], "count", len(hits))
print("max_rss_mb", rss / (1024 * 1024) if sys.platform == "darwin" else rss / 1024)
print("throughput_mb_s", len(data) / elapsed / 1e6)
