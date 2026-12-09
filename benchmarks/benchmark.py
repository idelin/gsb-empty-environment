from __future__ import annotations

import random
import time

from sparse_bipartite import ReferenceSparseBipartiteMatcher, SparseBipartiteMatcher


def make_matcher(cls, n, degree, seed):
    rng = random.Random(seed)
    matcher = cls(n, n)
    for r in range(n):
        choices = set(rng.sample(range(n), degree - 1))
        choices.add(r)
        for c in choices:
            matcher.set_cost(r, c, rng.randrange(0, 1000))
    return matcher


def frame_updates(rng, n, count):
    for _ in range(count):
        yield rng.randrange(n), rng.randrange(n), rng.randrange(0, 1000)


def run(n=1000, degree=8, frames=1000, tweaks=4, seed=7):
    rng = random.Random(seed)
    matcher = make_matcher(SparseBipartiteMatcher, n, degree, seed + 1)
    t0 = time.perf_counter()
    result = matcher.solve()
    cold = time.perf_counter() - t0
    t0 = time.perf_counter()
    for _ in range(frames):
        for r, c, value in frame_updates(rng, n, tweaks):
            matcher.set_cost(r, c, value)
        matcher.solve()
    compiled = time.perf_counter() - t0
    return cold, compiled, result


def run_reference(n=1000, degree=8, frames=20, tweaks=4, seed=7):
    rng = random.Random(seed)
    t0 = time.perf_counter()
    for _ in range(frames):
        matcher = make_matcher(ReferenceSparseBipartiteMatcher, n, degree, seed + 1)
        reference_rng = random.Random(seed + 2)
        for r, c, value in frame_updates(reference_rng, n, tweaks):
            matcher.set_cost(r, c, value)
        matcher.solve()
    elapsed = time.perf_counter() - t0
    return elapsed / frames


if __name__ == "__main__":
    cold, compiled, result = run()
    print(f"cold={cold:.6f}s frames={compiled:.6f}s cards={len(result.row_ind)}")
    one = run_reference()
    print(f"reference/frame={one:.6f}s projected_speedup={(one * 1000) / compiled:.1f}x")
