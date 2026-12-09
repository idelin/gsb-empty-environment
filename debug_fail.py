import random
from tests.test_matching import brute
from sparse_bipartite import SparseBipartiteMatcher, ReferenceSparseBipartiteMatcher, NoPerfectMatchingError

rng = random.Random(1)
for rows in range(1, 5):
    for cols in range(1, 5):
        for z in range(40):
            matrix = []
            for r in range(rows):
                row = []
                for c in range(cols):
                    if rng.random() < 0.2:
                        row.append(None)
                    else:
                        row.append(rng.randrange(0, 5))
                matrix.append(row)
            try:
                expected = brute(matrix)
            except NoPerfectMatchingError:
                continue
            try:
                a = SparseBipartiteMatcher.from_matrix(matrix).solve()
                b = ReferenceSparseBipartiteMatcher.from_matrix(matrix).solve()
            except Exception as exc:
                print("EXC", rows, cols, z, matrix, expected, type(exc), exc)
                raise
            if (a.row_ind, a.col_ind) != expected[:2] or (b.row_ind, b.col_ind) != expected[:2]:
                print("FAIL", rows, cols, z, matrix, expected, a, b)
                raise SystemExit
print("ok")
