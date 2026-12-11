import os
import time

n = 500_000_000
data = bytes((i * 37 + 11) & 255 for i in range(n)) if os.environ.get("GEN") else (b"abcdefghijklmnopqrstuvwxyz0123456789" * ((n // 36) + 1))[:n]
print("data", len(data), flush=True)
t = time.perf_counter()
x = 0
for c in data:
    x = (x + c) & 0xFFFFFFFF
print("plain loop", time.perf_counter() - t, hex(x))

table = [0] * 256
for i in range(256):
    table[i] = i * 2654435761 & 0xFFFFFFFF
t = time.perf_counter()
y = 0
for c in data:
    y = table[(y ^ c) & 255]
print("table loop", time.perf_counter() - t, y)

t = time.perf_counter()
count = data.count(b"abc123")
print("bytes.count", time.perf_counter() - t, count)

t = time.perf_counter()
pos = 0
count = 0
while True:
    pos = data.find(b"abcdef", pos)
    if pos < 0:
        break
    count += 1
    pos += 1
print("bytes.find overlap", time.perf_counter() - t, count)
