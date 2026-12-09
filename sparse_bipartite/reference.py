from __future__ import annotations

import heapq
from collections.abc import Iterable, Mapping

from ._core import (
    MatchResult,
    SparseBipartiteMatcher,
    _MISSING,
    _ext,
)
from .errors import NoPerfectMatchingError

_TOL = 1e-9
_INF = float("inf")

_SOURCE_ROW = 0
_ROW_COL = 1
_COL_SINK = 2


def _tight(value: float) -> bool:
    return abs(value) <= _TOL


class _Arc:
    __slots__ = ("to", "frm", "rev", "cap", "kind", "row", "col", "direction", "cost")

    def __init__(self, frm, to, rev, cap, kind, row, col, direction, cost):
        self.frm = frm
        self.to = to
        self.rev = rev
        self.cap = cap
        self.kind = kind
        self.row = row
        self.col = col
        self.direction = direction
        self.cost = cost


class _Residual:
    def __init__(self, n):
        self.n = n
        self.adj = [[] for _ in range(n)]
        self.arcs: list[_Arc] = []

    def add_pair(
        self,
        frm,
        to,
        fcap,
        rcap,
        kind,
        row,
        col,
        ftight,
        rtight,
        cost,
    ):
        fi = len(self.arcs)
        ri = fi + 1
        self.arcs.append(
            _Arc(frm, to, ri, fcap if ftight else 0, kind, row, col, 1, cost)
        )
        self.arcs.append(
            _Arc(to, frm, fi, rcap if rtight else 0, kind, row, col, -1, cost)
        )
        self.adj[frm].append(fi)
        self.adj[to].append(ri)
        return fi


def _push_arc(g, arc_index, match_row, owner_col, match_cost):
    a = g.arcs[arc_index]
    if a.cap <= 0:
        raise RuntimeError("residual arc has no capacity")
    g.arcs[a.rev].cap += 1
    a.cap -= 1
    if a.kind == _ROW_COL:
        if a.direction == 1:
            match_row[a.row] = a.col
            owner_col[a.col] = a.row
            match_cost[a.row] = a.cost
        else:
            if owner_col[a.col] == a.row:
                owner_col[a.col] = -1
            if match_row[a.row] == a.col:
                match_row[a.row] = -1
                match_cost[a.row] = 0.0


def _force_arc(g, arc_index, match_row, owner_col, match_cost):
    e = g.arcs[arc_index]
    if e.cap <= 0:
        return False
    start = e.to
    target = e.frm
    e.cap = 0
    pred_node = [-1] * g.n
    pred_arc = [-1] * g.n
    pred_node[start] = start
    stack = [start]
    while stack:
        u = stack.pop()
        if u == target:
            break
        for ai in g.adj[u]:
            a = g.arcs[ai]
            if a.cap <= 0:
                continue
            v = a.to
            if pred_node[v] == -1:
                pred_node[v] = u
                pred_arc[v] = ai
                stack.append(v)
    if pred_node[target] == -1:
        e.cap = 1
        return False
    path = []
    cur = target
    while cur != start:
        path.append(pred_arc[cur])
        cur = pred_node[cur]
    e.cap = 1
    _push_arc(g, arc_index, match_row, owner_col, match_cost)
    for ai in reversed(path):
        _push_arc(g, ai, match_row, owner_col, match_cost)
    return True


def _has_cycle(g):
    color = [0] * g.n
    for root in range(g.n):
        if color[root]:
            continue
        stack = [(root, 0)]
        color[root] = 1
        while stack:
            u, pos = stack[-1]
            if pos >= len(g.adj[u]):
                color[u] = 2
                stack.pop()
                continue
            ai = g.adj[u][pos]
            stack[-1] = (u, pos + 1)
            a = g.arcs[ai]
            if a.cap <= 0:
                continue
            v = a.to
            if color[v] == 1:
                return True
            if color[v] == 0:
                color[v] = 1
                stack.append((v, 0))
    return False


def _build_residual(n_rows, n_cols, indptr, indices, data, pot, match_row, owner_col):
    R = n_rows
    C = n_cols
    S = 0
    T = 1 + R + C
    g = _Residual(R + C + 2)
    src_arc = [-1] * R
    edge_arc = [-1] * len(indices)
    for r in range(R):
        matched = match_row[r] >= 0
        fwd = pot[S] - pot[1 + r]
        rev = pot[1 + r] - pot[S]
        src_arc[r] = g.add_pair(
            S,
            1 + r,
            0 if matched else 1,
            1 if matched else 0,
            _SOURCE_ROW,
            r,
            -1,
            not matched and _tight(fwd),
            matched and _tight(rev),
            0.0,
        )
    for r in range(R):
        for e in range(indptr[r], indptr[r + 1]):
            c = indices[e]
            cost = data[e]
            fwd = cost + pot[1 + r] - pot[1 + R + c]
            rev = -cost + pot[1 + R + c] - pot[1 + r]
            matched = match_row[r] == c
            edge_arc[e] = g.add_pair(
                1 + r,
                1 + R + c,
                0 if matched else 1,
                1 if matched else 0,
                _ROW_COL,
                r,
                c,
                not matched and _tight(fwd),
                matched and _tight(rev),
                cost,
            )
    for c in range(C):
        matched = owner_col[c] >= 0
        fwd = pot[1 + R + c] - pot[T]
        rev = pot[T] - pot[1 + R + c]
        g.add_pair(
            1 + R + c,
            T,
            0 if matched else 1,
            1 if matched else 0,
            _COL_SINK,
            -1,
            c,
            not matched and _tight(fwd),
            matched and _tight(rev),
            0.0,
        )
    return g, src_arc, edge_arc


def _canonicalize(
    n_rows, n_cols, indptr, indices, data, pot, match_row, owner_col, match_cost
):
    g, src_arc, edge_arc = _build_residual(
        n_rows, n_cols, indptr, indices, data, pot, match_row, owner_col
    )
    if not _has_cycle(g):
        return
    for r in range(n_rows):
        fi = src_arc[r]
        ri = g.arcs[fi].rev
        if match_row[r] >= 0:
            g.arcs[fi].cap = 0
            g.arcs[ri].cap = 0
            continue
        forced = _force_arc(g, fi, match_row, owner_col, match_cost)
        g.arcs[fi].cap = 0
        g.arcs[ri].cap = 0
        if forced and match_row[r] < 0:
            raise RuntimeError("reference canonicalization failed to include row")
    for r in range(n_rows):
        if match_row[r] < 0:
            continue
        chosen = -1
        chosen_arc = -1
        for e in range(indptr[r], indptr[r + 1]):
            c = indices[e]
            fi = edge_arc[e]
            if match_row[r] == c:
                chosen = c
                chosen_arc = fi
                break
            if g.arcs[fi].cap <= 0:
                continue
            if _force_arc(g, fi, match_row, owner_col, match_cost):
                chosen = c
                chosen_arc = fi
                break
        if chosen < 0 or match_row[r] != chosen:
            raise RuntimeError("reference canonicalization failed to assign row")
        g.arcs[chosen_arc].cap = 0
        g.arcs[g.arcs[chosen_arc].rev].cap = 0


def _solve_csr_python(n_rows, n_cols, indptr, indices, data):
    R = int(n_rows)
    C = int(n_cols)
    if R < 0 or C < 0:
        raise ValueError("dimensions must be non-negative")
    if len(indptr) != R + 1 or len(indices) != len(data):
        raise ValueError("invalid CSR")
    K = min(R, C)
    V = R + C + 2
    S = 0
    T = 1 + R + C
    pot = [0.0] * V
    match_row = [-1] * R
    owner_col = [-1] * C
    match_cost = [0.0] * R
    flow = 0
    if K:
        for _ in range(K):
            dist = [_INF] * V
            prev = [-1] * V
            prev_cost = [0.0] * V
            dist[S] = 0.0
            heap = [(0.0, S)]
            while heap:
                d, u = heapq.heappop(heap)
                if d != dist[u]:
                    continue
                if dist[T] < _INF / 2 and d > dist[T]:
                    break
                if u == S:
                    for r in range(R):
                        if match_row[r] >= 0:
                            continue
                        reduced = pot[S] - pot[1 + r]
                        if reduced < -_TOL:
                            continue
                        reduced = max(0.0, reduced)
                        nd = d + reduced
                        v = 1 + r
                        if nd < dist[v]:
                            dist[v] = nd
                            prev[v] = S
                            prev_cost[v] = 0.0
                            heapq.heappush(heap, (nd, v))
                    continue
                if u == T:
                    for c in range(C):
                        if owner_col[c] < 0:
                            continue
                        reduced = pot[T] - pot[1 + R + c]
                        if reduced < -_TOL:
                            continue
                        reduced = max(0.0, reduced)
                        nd = d + reduced
                        v = 1 + R + c
                        if nd < dist[v]:
                            dist[v] = nd
                            prev[v] = T
                            prev_cost[v] = 0.0
                            heapq.heappush(heap, (nd, v))
                    continue
                if 1 <= u <= R:
                    r = u - 1
                    matched = match_row[r]
                    for e in range(indptr[r], indptr[r + 1]):
                        c = indices[e]
                        if c == matched:
                            continue
                        reduced = data[e] + pot[1 + r] - pot[1 + R + c]
                        if reduced < -_TOL:
                            continue
                        reduced = max(0.0, reduced)
                        nd = d + reduced
                        v = 1 + R + c
                        if nd < dist[v]:
                            dist[v] = nd
                            prev[v] = u
                            prev_cost[v] = data[e]
                            heapq.heappush(heap, (nd, v))
                    continue
                if 1 + R <= u < T:
                    c = u - 1 - R
                    owner = owner_col[c]
                    if owner >= 0:
                        reduced = -match_cost[owner] + pot[u] - pot[1 + owner]
                        if reduced < -_TOL:
                            continue
                        reduced = max(0.0, reduced)
                        nd = d + reduced
                        v = 1 + owner
                        if nd < dist[v]:
                            dist[v] = nd
                            prev[v] = u
                            prev_cost[v] = 0.0
                            heapq.heappush(heap, (nd, v))
                    else:
                        reduced = pot[u] - pot[T]
                        if reduced < -_TOL:
                            continue
                        reduced = max(0.0, reduced)
                        nd = d + reduced
                        if nd < dist[T]:
                            dist[T] = nd
                            prev[T] = u
                            prev_cost[T] = 0.0
                            heapq.heappush(heap, (nd, T))
            if prev[T] < 0:
                raise NoPerfectMatchingError("no complete matching exists")
            D = dist[T]
            for v in range(V):
                pot[v] += dist[v] if dist[v] < D else D
            path = []
            cur = T
            while cur != -1:
                path.append(cur)
                if cur == S:
                    break
                cur = prev[cur]
            if cur != S:
                raise RuntimeError("failed to reconstruct augmenting path")
            path.reverse()
            for i in range(len(path) - 1):
                a, b = path[i], path[i + 1]
                if 1 <= a <= R and 1 + R <= b < T:
                    r = a - 1
                    c = b - 1 - R
                    match_row[r] = c
                    owner_col[c] = r
                    match_cost[r] = prev_cost[b]
                elif 1 + R <= a < T and 1 <= b <= R:
                    r = b - 1
                    c = a - 1 - R
                    if owner_col[c] == r:
                        owner_col[c] = -1
                    if match_row[r] == c:
                        match_row[r] = -1
                        match_cost[r] = 0.0
            flow += 1
    if flow != K:
        raise NoPerfectMatchingError("no complete matching exists")
    _canonicalize(
        R, C, indptr, indices, data, pot, match_row, owner_col, match_cost
    )
    rows = [r for r in range(R) if match_row[r] >= 0]
    cols = [match_row[r] for r in rows]
    total = sum(match_cost[r] for r in rows)
    return rows, cols, total


class ReferenceSparseBipartiteMatcher(SparseBipartiteMatcher):
    def __init__(self, *args, **kwargs):
        native = _ext.Matcher
        _ext.Matcher = _NoNativeMatcher
        try:
            super().__init__(*args, **kwargs)
        finally:
            _ext.Matcher = native
        self._native = None

    def solve(self) -> MatchResult:
        indptr, indices, data = self._build_csr()
        try:
            rows, cols, total = _solve_csr_python(
                self.n_rows, self._n_cols, indptr, indices, data
            )
        except NoPerfectMatchingError:
            raise
        total_value = int(total) if total == int(total) else total
        return MatchResult(rows, cols, total_value)

    match = solve
    solve_exact = solve
    __call__ = solve


class _NoNativeMatcher:
    def reset(self):
        return None


def reference_solve(
    n_rows=None,
    n_cols=None,
    costs=None,
    *,
    edges=None,
    cost_matrix=None,
    csr=None,
    forbidden=_MISSING,
) -> MatchResult:
    matcher = ReferenceSparseBipartiteMatcher(
        n_rows,
        n_cols,
        costs,
        edges=edges,
        cost_matrix=cost_matrix,
        csr=csr,
        forbidden=forbidden,
    )
    return matcher.solve()


def reference_solve_csr(n_rows, n_cols, indptr, indices, data, **kwargs) -> MatchResult:
    return ReferenceSparseBipartiteMatcher.from_csr(
        n_rows, n_cols, indptr, indices, data, **kwargs
    ).solve()


def pure_python_solve(*args, **kwargs) -> MatchResult:
    return reference_solve(*args, **kwargs)


python_solve = pure_python_solve
