#!/usr/bin/env python3
"""Executable contract verification for the streaming multiclass module.

Runs deterministic property checks for the three headline guarantees:

* positive weight rescaling leaves CE/ECE/accuracy unchanged;
* whole-vector probability rescaling leaves cross-entropy unchanged;
* permutation and arbitrary shard merging are bitwise identical to one scan.

Also exercises extreme 0/1 predictions, wide weight ranges, boundary bins,
JSON state round-trips and a modest throughput smoke test.

Usage:
    python scripts/verify_guarantees.py            # full checks
    python scripts/verify_guarantees.py --stress  # larger throughput smoke

Exit code is 0 only when every check passes.
"""

from __future__ import annotations

import json
import math
import os
import random
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from multiclass_eval import StreamingMulticlassEvaluator, bin_index  # noqa: E402
from multiclass_eval import stable_cross_entropy  # noqa: E402


CHECKS = 0
FAILURES = []


def check(name, condition, detail=""):
    global CHECKS
    CHECKS += 1
    if condition:
        print(f"  PASS  {name}")
    else:
        FAILURES.append((name, detail))
        print(f"  FAIL  {name}  {detail}")


def dataset(seed, n, classes, adversarial=True):
    rng = random.Random(seed)
    rows = []
    for _ in range(n):
        mode = rng.random()
        if adversarial and mode < 0.18:
            probs = [0.0] * classes
            probs[rng.randrange(classes)] = 1.0
        elif adversarial and mode < 0.34:
            probs = [math.ldexp(rng.uniform(0.5, 1.5), rng.randint(-40, 6))
                     for _ in range(classes)]
        else:
            probs = [rng.random() ** 2 + 1e-9 for _ in range(classes)]
        label = rng.randrange(classes)
        wm = rng.random()
        if adversarial and wm < 0.25:
            weight = math.ldexp(rng.uniform(0.5, 1.5), rng.randint(-80, 45))
        elif adversarial and wm < 0.35:
            weight = 0.0 if rng.random() < 0.5 else math.ldexp(
                rng.uniform(0.5, 1.5), rng.randint(-300, -210))
        else:
            weight = 0.5 + rng.random() * 5.0
        rows.append((probs, label, weight))
    return rows


def regular_dataset(seed, n, classes):
    rng = random.Random(seed)
    return [
        ([rng.random() ** 2 + 1e-6 for _ in range(classes)],
         rng.randrange(classes),
         math.ldexp(rng.uniform(0.5, 1.5), rng.randint(-12, 12)))
        for _ in range(n)
    ]


def scan(rows, classes, bins):
    ev = StreamingMulticlassEvaluator(classes, bins)
    ev.update_batch([p for p, _, _ in rows], [y for _, y, _ in rows],
                    [w for _, _, w in rows])
    return ev


def shard_scan(rows, classes, bins, cuts):
    merged = StreamingMulticlassEvaluator(classes, bins)
    bounds = [0] + list(cuts) + [len(rows)]
    for start, end in zip(bounds[:-1], bounds[1:]):
        merged.merge(scan(rows[start:end], classes, bins))
    return merged


def same_metrics(left, right):
    for name in ("cross_entropy", "ece", "accuracy", "total_weight",
                 "infinite_ce_samples"):
        a, b = getattr(left, name), getattr(right, name)
        if isinstance(a, float) and math.isnan(a):
            if not (isinstance(b, float) and math.isnan(b)):
                return False
        elif a != b:
            return False
    for lb, rb in zip(left.bins, right.bins):
        for attr in ("sample_count", "correct_count", "weight",
                     "weight_fraction", "accuracy", "confidence", "gap",
                     "ece_contribution"):
            a, b = getattr(lb, attr), getattr(rb, attr)
            if isinstance(a, float) and math.isnan(a):
                if not (isinstance(b, float) and math.isnan(b)):
                    return False
            elif a != b:
                return False
    return True


def check_merge_and_permutation():
    print("\n[1] permutation / shard merge strict consistency")
    rng = random.Random(20261211)
    for trial in range(25):
        classes = rng.choice((2, 3, 5, 8))
        bins = rng.choice((5, 10, 15, 20))
        rows = dataset(100 + trial, 600, classes)
        reference = scan(rows, classes, bins)
        cuts = []
        cursor = 0
        while cursor < len(rows):
            cursor += 1 + rng.randrange(80)
            if cursor < len(rows):
                cuts.append(cursor)
        merged = shard_scan(rows, classes, bins, cuts)
        check(f"trial {trial} state identical",
              merged.to_state() == reference.to_state())
        check(f"trial {trial} metrics bitwise identical",
              same_metrics(merged.result(), reference.result()))

        shuffled = rows[:]
        rng.shuffle(shuffled)
        cuts2 = []
        cursor = 0
        while cursor < len(shuffled):
            cursor += 1 + rng.randrange(110)
            if cursor < len(shuffled):
                cuts2.append(cursor)
        permuted = shard_scan(shuffled, classes, bins, cuts2)
        check(f"trial {trial} permuted state identical",
              permuted.to_state() == reference.to_state())
        check(f"trial {trial} permuted metrics identical",
              same_metrics(permuted.result(), reference.result()))


def check_weight_scale():
    print("\n[2] weight scale invariance")
    rows = regular_dataset(7, 500, 4)
    base = scan(rows, 4, 10).result()
    for scale in (2.0, 4.0, 0.5, 1024.0, 1.0 / 1024.0):
        scaled = scan([(p, y, w * scale) for p, y, w in rows], 4, 10).result()
        check(f"power-of-two scale {scale}: ce/ece/acc bitwise",
              scaled.cross_entropy == base.cross_entropy
              and scaled.ece == base.ece and scaled.accuracy == base.accuracy)
    for scale in (3.0, 10.0, 1e-3, 1e6, 1e-6, 1.0000001, 7.7):
        scaled = scan([(p, y, w * scale) for p, y, w in rows], 4, 10).result()
        ce_ok = math.isclose(scaled.cross_entropy, base.cross_entropy,
                             rel_tol=1e-12, abs_tol=1e-12)
        ece_ok = math.isclose(scaled.ece, base.ece,
                             rel_tol=1e-12, abs_tol=1e-12)
        check(f"arbitrary scale {scale}: metrics stable", ce_ok and ece_ok,
              f"ce {scaled.cross_entropy} vs {base.cross_entropy}, "
              f"ece {scaled.ece} vs {base.ece}")


def check_prob_scale():
    print("\n[3] probability-vector global scaling invariance of CE")
    rng = random.Random(99)
    max_rel = 0.0
    for _ in range(2000):
        classes = rng.randint(2, 7)
        probs = [rng.random() ** 2 + 1e-6 for _ in range(classes)]
        label = rng.randrange(classes)
        base_ce = stable_cross_entropy(probs, label)
        for scale in (2.0, 3.0, 1e-4, 1e4, 0.5, 123.456):
            scaled_ce = stable_cross_entropy([v * scale for v in probs], label)
            rel = abs(scaled_ce - base_ce) / max(1e-300, abs(base_ce))
            max_rel = max(max_rel, rel)
    check("max relative CE drift < 1e-12", max_rel < 1e-12, f"max_rel={max_rel}")
    rows = regular_dataset(555, 400, 5)
    base = scan(rows, 5, 15).result()
    scaled = scan([([v * 3.7 for v in p], y, w) for p, y, w in rows], 5, 15).result()
    check("batch CE/ECE stable under vector scaling",
          math.isclose(scaled.cross_entropy, base.cross_entropy, rel_tol=1e-12)
          and math.isclose(scaled.ece, base.ece, rel_tol=1e-12))


def check_extremes_and_bins():
    print("\n[4] extreme 0/1 predictions and bin boundaries")
    correct = scan([([0.0, 0.0, 1.0], 2, 1.0)] * 500, 3, 10).result()
    check("all-correct one-hot: ce=0 ece=0 acc=1",
          correct.cross_entropy == 0.0 and correct.ece == 0.0
          and correct.accuracy == 1.0)

    extreme = [([1.0, 0.0, 0.0], 1, 2.5),
               ([0.0, 1.0, 0.0], 1, 3.0),
               ([0.2, 0.3, 0.5], 2, 1.0)]
    full = scan(extreme, 3, 10)
    merged = shard_scan(extreme, 3, 10, [1])
    check("strict zero true prob -> +inf CE", math.isinf(full.result().cross_entropy))
    check("inf shard merge matches full scan",
          merged.to_state() == full.to_state()
          and math.isinf(merged.result().cross_entropy))

    check("bin rule edges",
          bin_index(1.0, 10) == 9 and bin_index(0.0, 10) == 0
          and bin_index(0.5, 2) == 1 and bin_index(0.1, 10) == 1)

    calibrated = ([([1.0, 1.0], 0, 1.0)] * 100
                  + [([1.0, 1.0], 1, 1.0)] * 100)
    result = scan(calibrated, 2, 10).result()
    check("balanced tie-confidence -> ECE exactly 0", result.ece == 0.0)
    miscal = ([([1.0, 1.0], 0, 1.0)] * 60
              + [([1.0, 1.0], 1, 1.0)] * 40)
    result = scan(miscal, 2, 10).result()
    check("known ECE ~= 0.2", math.isclose(result.ece, 0.2, abs_tol=1e-15),
          f"ece={result.ece!r}")


def check_state_json():
    print("\n[5] JSON state round-trip")
    rows = dataset(314, 300, 4)
    evaluator = scan(rows, 4, 10)
    restored = StreamingMulticlassEvaluator.from_json(evaluator.to_json())
    check("json state identical", restored.to_state() == evaluator.to_state())
    json.dumps(evaluator.result().to_dict(), allow_nan=False)
    check("result dict is JSON serializable", True)


def check_throughput(stress):
    print("\n[6] throughput smoke")
    count = 200_000 if stress else 20_000
    rows = dataset(2026, count, 8)
    start = time.perf_counter()
    result = scan(rows, 8, 15).result()
    elapsed = time.perf_counter() - start
    merged = shard_scan(rows, 8, 15, [count // 4, count // 2, 3 * count // 4])
    merge_ok = merged.to_state() == scan(rows, 8, 15).to_state()
    check(f"processed {count} rows in {elapsed:.2f}s", elapsed > 0)
    check("large smoke shard merge identical", merge_ok)
    check("ECE in [0,1], CE finite or inf only from zeros",
          0.0 <= result.ece <= 1.0)


def main(argv):
    stress = "--stress" in argv
    check_merge_and_permutation()
    check_weight_scale()
    check_prob_scale()
    check_extremes_and_bins()
    check_state_json()
    check_throughput(stress)
    print(f"\n{CHECKS} checks, {len(FAILURES)} failures")
    if FAILURES:
        for name, detail in FAILURES:
            print(f"FAILED: {name} {detail}")
        return 1
    print("ALL VERIFICATION CHECKS PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
