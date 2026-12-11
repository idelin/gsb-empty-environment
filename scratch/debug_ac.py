import os
import sys

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))
import solution

rule_count = int(os.environ.get("RULES", "5000"))
mb = 1
n = mb * 1024 * 1024
line = b"2026-12-12 03:00:00 INFO host-12 user=alice event=login code=200 path=/api/v1/users/12345 latency=12ms message=ok trace=0123456789abcdef\n"
line = line + b"x" * (256 - len(line))
data = line * (n // 256)
rules = [b"ev_%05d_[a-z]{%d}_[0-9]{%d}" % (i, 1 + i % 5, 1 + i % 7) for i in range(rule_count)]
scanner = solution.BatchRegexScanner(rules)

candidate_literals = []
literal_index = {}
for group in scanner.groups:
    for literal in group.info.required:
        if literal not in literal_index:
            literal_index[literal] = len(candidate_literals)
            candidate_literals.append(literal)
print("candidates", len(candidate_literals), candidate_literals[:5])
count_ac = solution._NativeAC(candidate_literals)
count_ac.scan(data, None)
counts = count_ac.counts()
print("counts max", max(counts), "nonzero", sum(c > 0 for c in counts), counts[:10])
count_ac.close()

selected = []
for group in scanner.groups:
    best = min(group.info.required, key=lambda literal: (counts[literal_index[literal]], -len(literal), literal))
    selected.append(best)
print("selected", len(selected), "unique", len(set(selected)), selected[:3])

scan_ac = solution._NativeAC(selected)
owners = [[group_id] for group_id in range(len(scanner.groups))]
internal = []
sink = solution._IntervalSink(scanner, data, owners, internal)
scan_ac.scan(data, sink.emit)
sink.flush_all()
print("sink error", repr(sink.error), "failed", sink.failed_groups, "pending", len(sink.pending), "hits", len(internal))
scan_ac.close()
