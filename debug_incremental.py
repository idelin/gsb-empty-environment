import random
from sparse_bipartite import SparseBipartiteMatcher, ReferenceSparseBipartiteMatcher, NoPerfectMatchingError

rng = random.Random(2)
rows, cols = 30, 20
matcher = SparseBipartiteMatcher(rows, cols)
reference = ReferenceSparseBipartiteMatcher(rows, cols)
for step in range(50):
    for _ in range(5):
        r, c = rng.randrange(rows), rng.randrange(cols)
        value = rng.randrange(0, 100)
        matcher.set_cost(r, c, value)
        reference.set_cost(r, c, value)
    print(step, matcher.n_edges)
    try:
        got = matcher.solve()
    except Exception as exc:
        print("compiled fail", step, type(exc), exc)
        print("reference", reference.solve())
        print("cache", matcher._native.cache_info())
        raise
    expected = reference.solve()
    if (got.row_ind, got.col_ind) != (expected.row_ind, expected.col_ind):
        print("MISMATCH", step, got, expected)
        break
