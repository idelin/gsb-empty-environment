import re
import time

N = 500_000_000
rule_count = 5000
lits = []
for i in range(rule_count):
    lits.append(b"RULE_%04d_" % i + bytes((65 + (i * 7 + j * 13) % 26 for j in range(8))))

block = b"\n".join(lits) + b"\n" + b"x" * 4096
repeats = (N // len(block)) + 1
data = (block * repeats)[:N]
print("data", len(data), "block", len(block), "lits", len(lits), flush=True)

alt = b"|".join(re.escape(x) for x in lits)
for mode in ("normal", "lookahead"):
    pat = b"(" + alt + b")" if mode == "normal" else b"(?=(" + alt + b"))"
    t = time.perf_counter()
    rx = re.compile(pat)
    print(mode, "compile", time.perf_counter() - t, "pattern", len(pat), flush=True)
    t = time.perf_counter()
    count = 0
    total = 0
    for m in rx.finditer(data):
        count += 1
        total += len(m.group(1) or b"")
    print(mode, "scan iter", time.perf_counter() - t, "events", count, "bytes", total, flush=True)

t = time.perf_counter()
rx = re.compile(alt)
print("compile bare", time.perf_counter() - t)
t = time.perf_counter()
count = 0
for m in rx.finditer(data):
    count += 1
print("bare iter", time.perf_counter() - t, count)
