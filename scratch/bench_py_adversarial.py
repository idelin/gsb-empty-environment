import os
import re
import sys
import time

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
    b"a+",
    b"[a-z]+",
]
for pattern in rules:
    rx = re.compile(pattern)
    start = time.perf_counter()
    try:
        hits = [(m.start(), m.end()) for m in rx.finditer(data)]
        elapsed = time.perf_counter() - start
        print(pattern, "elapsed", round(elapsed, 3), "hits", hits[:5], "count", len(hits), flush=True)
    except Exception as exc:
        print(pattern, "ERROR", exc, flush=True)
