from __future__ import annotations

import array
import math
from collections.abc import Iterable, Mapping, Sequence
from dataclasses import dataclass
from typing import Any

from ._build import ensure_extension
from .errors import InvalidCostError, NoPerfectMatchingError

_ext = ensure_extension()
_NativeNoPerfectMatchingError = getattr(_ext, "NoPerfectMatchingError", RuntimeError)

_MISSING = object()


def _is_matrix(value: Any) -> bool:
    if isinstance(value, (str, bytes, bytearray, Mapping)):
        return False
    if all(hasattr(value, name) for name in ("shape", "tolist")):
        return True
    if not isinstance(value, Sequence):
        return False
    if len(value) == 0:
        return True
    first = value[0]
    return isinstance(first, Sequence) and not isinstance(first, (str, bytes, bytearray))


def _normalize_cost(value: Any, forbidden: tuple[Any, ...]) -> float | None:
    if value is None:
        return None
    if forbidden:
        for marker in forbidden:
            if marker is value:
                return None
    if isinstance(value, bool):
        value = int(value)
    try:
        cost = float(value)
    except (TypeError, ValueError) as exc:
        raise InvalidCostError(f"edge cost is not numeric: {value!r}") from exc
    if not math.isfinite(cost):
        return None
    if cost < 0.0:
        raise InvalidCostError("edge costs must be finite and non-negative")
    return 0.0 if cost == 0.0 else cost


def _default_forbidden() -> tuple[Any, ...]:
    return (None, math.inf, -math.inf, math.nan)


@dataclass(frozen=True)
class MatchResult:
    row_ind: list[int]
    col_ind: list[int]
    total_cost: float

    @property
    def assignment(self) -> list[tuple[int, int]]:
        return list(zip(self.row_ind, self.col_ind))

    @property
    def matches(self) -> list[tuple[int, int]]:
        return self.assignment

    @property
    def matching(self) -> list[tuple[int, int]]:
        return self.assignment

    @property
    def pairs(self) -> list[tuple[int, int]]:
        return self.assignment

    @property
    def cardinality(self) -> int:
        return len(self.row_ind)

    @property
    def optimal(self) -> bool:
        return True

    def as_tuple(self) -> tuple[list[int], list[int]]:
        return self.row_ind, self.col_ind

    def __iter__(self):
        return iter((self.row_ind, self.col_ind))

    def __len__(self) -> int:
        return 2

    def __getitem__(self, index):
        return (self.row_ind, self.col_ind)[index]

    def __repr__(self) -> str:
        return (
            f"MatchResult(row_ind={self.row_ind!r}, col_ind={self.col_ind!r}, "
            f"total_cost={self.total_cost!r})"
        )


class SparseBipartiteMatcher:
    def __init__(
        self,
        n_rows: Any = None,
        n_cols: int | None = None,
        costs: Any = None,
        *,
        edges: Any = None,
        cost_matrix: Any = None,
        csr: Any = None,
        forbidden: tuple[Any, ...] | Any = _MISSING,
    ) -> None:
        self._forbidden = _default_forbidden() if forbidden is _MISSING else tuple(forbidden)
        self._rows: list[dict[int, float]] = []
        self._n_cols = 0
        self._n_edges = 0
        self._csr_cache: tuple[array.array, array.array, array.array] | None = None
        self._native = _ext.Matcher()

        if cost_matrix is not None:
            if n_cols is not None or costs is not None or edges is not None or csr is not None:
                raise TypeError("cost_matrix cannot be combined with other graph inputs")
            self._load_dense(cost_matrix)
            return
        if csr is not None:
            if n_cols is None or costs is not None or edges is not None:
                raise TypeError("csr requires n_rows, n_cols, and csr=(indptr, indices, data)")
            self._load_csr(int(n_rows), int(n_cols), csr)
            return
        if n_rows is not None and n_cols is None and costs is None and edges is None and _is_matrix(n_rows):
            self._load_dense(n_rows)
            return
        if n_rows is not None and n_cols is None and costs is None and edges is not None:
            if isinstance(n_rows, Mapping):
                self._load_edge_mapping(n_rows)
                return
        if n_rows is None and edges is not None:
            self._load_edges_infer(edges)
            return
        if n_rows is None:
            raise TypeError("matrix, CSR, or sparse edge data is required")
        if n_cols is None:
            raise TypeError("n_cols is required")
        self._reset_dims(int(n_rows), int(n_cols))

        if costs is not None:
            if edges is not None:
                raise TypeError("pass either costs or edges, not both")
            edges = costs
        if edges is not None:
            self.add_edges(edges)

    def _reset_dims(self, n_rows: int, n_cols: int) -> None:
        if n_rows < 0 or n_cols < 0:
            raise ValueError("dimensions must be non-negative")
        self._rows = [dict() for _ in range(n_rows)]
        self._n_cols = n_cols
        self._n_edges = 0
        self._invalidate()

    def _invalidate(self) -> None:
        self._csr_cache = None

    def _load_dense(self, matrix: Any) -> None:
        if hasattr(matrix, "tolist"):
            matrix = matrix.tolist()
        if not _is_matrix(matrix):
            raise TypeError("cost_matrix must be a two-dimensional sequence")
        data = list(matrix)
        if data and not isinstance(data[0], (list, tuple)):
            data = [list(row) for row in data]
        n_rows = len(data)
        n_cols = max((len(row) for row in data), default=0)
        self._reset_dims(n_rows, n_cols)
        for r, row in enumerate(data):
            for c, value in enumerate(row):
                cost = _normalize_cost(value, self._forbidden)
                if cost is not None:
                    self._rows[r][c] = cost
                    self._n_edges += 1

    def _load_csr(self, n_rows: int, n_cols: int, csr: Any) -> None:
        try:
            indptr, indices, data = csr
        except (TypeError, ValueError) as exc:
            raise TypeError("csr must be a 3-tuple (indptr, indices, data)") from exc
        indptr = list(indptr)
        indices = list(indices)
        data = list(data)
        if len(indptr) != n_rows + 1 or len(indices) != len(data):
            raise ValueError("invalid CSR lengths")
        self._reset_dims(n_rows, n_cols)
        for r in range(n_rows):
            start, stop = int(indptr[r]), int(indptr[r + 1])
            for e in range(start, stop):
                c = int(indices[e])
                if c < 0 or c >= n_cols:
                    raise IndexError("CSR column index out of range")
                cost = _normalize_cost(data[e], self._forbidden)
                if cost is None:
                    continue
                if c in self._rows[r]:
                    self._n_edges -= 1
                self._rows[r][c] = cost
                self._n_edges += 1
        self._invalidate()

    def _load_edge_mapping(self, mapping: Mapping[Any, Any]) -> None:
        rows = [int(key[0]) for key in mapping]
        cols = [int(key[1]) for key in mapping]
        n_rows = max(rows) + 1 if rows else 0
        n_cols = max(cols) + 1 if cols else 0
        self._reset_dims(n_rows, n_cols)
        self.add_edges(mapping)

    def _load_edges_infer(self, edges: Iterable[Any]) -> None:
        triples = list(edges.items()) if isinstance(edges, Mapping) else list(edges)
        if not triples:
            self._reset_dims(0, 0)
            return
        if isinstance(triples[0][0], tuple):
            triples = [(key[0], key[1], value) for key, value in triples]
        rows = [int(edge[0]) for edge in triples]
        cols = [int(edge[1]) for edge in triples]
        self._reset_dims(max(rows) + 1, max(cols) + 1)
        self.add_edges(triples)

    @classmethod
    def from_matrix(cls, matrix: Any, **kwargs) -> "SparseBipartiteMatcher":
        return cls(cost_matrix=matrix, **kwargs)

    from_dense = from_matrix

    @classmethod
    def from_edges(
        cls, n_rows: int, n_cols: int, edges: Iterable[Any], **kwargs
    ) -> "SparseBipartiteMatcher":
        return cls(n_rows, n_cols, edges=edges, **kwargs)

    @classmethod
    def from_coo(
        cls,
        rows: Iterable[int],
        cols: Iterable[int],
        costs: Iterable[Any],
        n_rows: int | None = None,
        n_cols: int | None = None,
        **kwargs,
    ) -> "SparseBipartiteMatcher":
        rows = [int(x) for x in rows]
        cols = [int(x) for x in cols]
        costs = list(costs)
        if len(rows) != len(cols) or len(rows) != len(costs):
            raise ValueError("COO arrays must have equal lengths")
        if n_rows is None:
            n_rows = max(rows, default=-1) + 1
        if n_cols is None:
            n_cols = max(cols, default=-1) + 1
        return cls(n_rows, n_cols, edges=zip(rows, cols, costs), **kwargs)

    @classmethod
    def from_csr(
        cls, n_rows: int, n_cols: int, indptr, indices, data, **kwargs
    ) -> "SparseBipartiteMatcher":
        return cls(n_rows, n_cols, csr=(indptr, indices, data), **kwargs)

    @classmethod
    def from_dict(
        cls, mapping: Mapping[tuple[int, int], Any], **kwargs
    ) -> "SparseBipartiteMatcher":
        return cls(None, None, edges=mapping, **kwargs)

    @property
    def n_rows(self) -> int:
        return len(self._rows)

    @property
    def n_cols(self) -> int:
        return self._n_cols

    @property
    def shape(self) -> tuple[int, int]:
        return self.n_rows, self.n_cols

    @property
    def n_edges(self) -> int:
        return self._n_edges

    @property
    def num_edges(self) -> int:
        return self._n_edges

    def _check_cell(self, row: int, col: int) -> tuple[int, int]:
        row, col = int(row), int(col)
        if row < 0:
            row += self.n_rows
        if col < 0:
            col += self._n_cols
        if row < 0 or row >= self.n_rows or col < 0 or col >= self._n_cols:
            raise IndexError("edge index out of range")
        return row, col

    def get_cost(self, row: int, col: int, default: Any = None) -> Any:
        row, col = self._check_cell(row, col)
        return self._rows[row].get(col, default)

    get_weight = get_cost

    def set_cost(self, row: int, col: int, value: Any) -> None:
        row, col = self._check_cell(row, col)
        cost = _normalize_cost(value, self._forbidden)
        previous = self._rows[row].get(col)
        if cost is None:
            if previous is not None:
                del self._rows[row][col]
                self._n_edges -= 1
                self._invalidate()
            return
        if previous is None:
            self._n_edges += 1
        self._rows[row][col] = cost
        self._invalidate()

    set_weight = set_cost

    def add_edge(self, row: int, col: int, cost: Any) -> None:
        self.set_cost(row, col, cost)

    def remove_edge(self, row: int, col: int) -> None:
        self.set_cost(row, col, None)

    delete_edge = remove_edge

    def add_edges(self, edges: Iterable[Any] | Mapping[Any, Any]) -> None:
        items = edges.items() if isinstance(edges, Mapping) else edges
        for edge in items:
            if isinstance(edge, tuple) and len(edge) == 2 and isinstance(edge[0], tuple):
                (row, col), value = edge
            else:
                row, col, value = edge
            self.set_cost(row, col, value)

    def remove_edges(self, edges: Iterable[Any] | Mapping[Any, Any]) -> None:
        items = edges.keys() if isinstance(edges, Mapping) else edges
        for edge in items:
            if isinstance(edge, tuple) and len(edge) == 2 and isinstance(edge[0], tuple):
                row, col = edge[0]
            elif isinstance(edge, tuple) and len(edge) == 2:
                row, col = edge
            else:
                row, col, _ = edge
            self.remove_edge(row, col)

    def update(self, *args, **kwargs) -> None:
        if kwargs:
            if isinstance(args[0], Mapping) if args else False:
                pass
            for key, value in kwargs.items():
                if key in ("rows", "cols", "costs"):
                    raise TypeError("use update(rows, cols, values)")
        if len(args) == 1:
            self.add_edges(args[0])
            return
        if len(args) == 2 and "values" in kwargs:
            args = (args[0], args[1], kwargs["values"])
        if len(args) == 3:
            rows, cols, values = args
            if isinstance(rows, Mapping):
                raise TypeError("invalid update arguments")
            rows = list(rows)
            cols = list(cols)
            values = list(values)
            if len(rows) != len(cols) or len(rows) != len(values):
                raise ValueError("rows, cols, and values must have equal lengths")
            for r, c, value in zip(rows, cols, values):
                self.set_cost(r, c, value)
            return
        raise TypeError("update expects (edges), ((rows, cols, values)), or (row, col, cost)")

    update_costs = update

    def add_rows(self, count: int = 1) -> None:
        count = int(count)
        if count < 0:
            raise ValueError("row count must be non-negative")
        self._rows.extend({} for _ in range(count))
        self._invalidate()

    add_nodes_rows = add_rows

    def add_cols(self, count: int = 1) -> None:
        count = int(count)
        if count < 0:
            raise ValueError("column count must be non-negative")
        self._n_cols += count
        self._invalidate()

    add_nodes_cols = add_cols

    def remove_rows(self, indices: Iterable[int] | int) -> None:
        if isinstance(indices, int):
            indices = [indices]
        remove = {self._check_row_index(i) for i in indices}
        new_rows = []
        for r, row in enumerate(self._rows):
            if r in remove:
                self._n_edges -= len(row)
            else:
                new_rows.append(row)
        self._rows = new_rows
        self._invalidate()

    def remove_cols(self, indices: Iterable[int] | int) -> None:
        if isinstance(indices, int):
            indices = [indices]
        remove = {self._check_col_index(i) for i in indices}
        new_rows = []
        for row in self._rows:
            new = {}
            for c, cost in row.items():
                if c in remove:
                    self._n_edges -= 1
                    continue
                shift = sum(1 for x in remove if x < c)
                new[c - shift] = cost
            new_rows.append(new)
        self._rows = new_rows
        self._n_cols -= len(remove)
        self._invalidate()

    def _check_row_index(self, index: int) -> int:
        index = int(index)
        if index < 0:
            index += self.n_rows
        if index < 0 or index >= self.n_rows:
            raise IndexError("row index out of range")
        return index

    def _check_col_index(self, index: int) -> int:
        index = int(index)
        if index < 0:
            index += self._n_cols
        if index < 0 or index >= self._n_cols:
            raise IndexError("column index out of range")
        return index

    def resize(self, n_rows: int, n_cols: int) -> None:
        n_rows, n_cols = int(n_rows), int(n_cols)
        if n_rows < 0 or n_cols < 0:
            raise ValueError("dimensions must be non-negative")
        if n_rows < self.n_rows:
            for row in self._rows[n_rows:]:
                self._n_edges -= len(row)
            self._rows = self._rows[:n_rows]
        elif n_rows > self.n_rows:
            self._rows.extend({} for _ in range(n_rows - self.n_rows))
        for row in self._rows:
            for c in list(row):
                if c >= n_cols:
                    del row[c]
                    self._n_edges -= 1
        self._n_cols = n_cols
        self._invalidate()

    def clear(self) -> None:
        for row in self._rows:
            row.clear()
        self._n_edges = 0
        self._invalidate()

    def clone(self) -> "SparseBipartiteMatcher":
        other = SparseBipartiteMatcher(self.n_rows, self._n_cols, forbidden=self._forbidden)
        other._rows = [dict(row) for row in self._rows]
        other._n_edges = self._n_edges
        other._invalidate()
        return other

    copy = clone

    def reset_cache(self) -> None:
        self._native.reset()

    reset = reset_cache

    def _build_csr(self) -> tuple[array.array, array.array, array.array]:
        if self._csr_cache is not None:
            return self._csr_cache
        indptr = array.array("q", [0])
        indices = array.array("i")
        data = array.array("d")
        count = 0
        for row in self._rows:
            for c in sorted(row):
                indices.append(c)
                data.append(row[c])
                count += 1
            indptr.append(count)
        self._csr_cache = (indptr, indices, data)
        return self._csr_cache

    def to_csr(self, copy: bool = True):
        indptr, indices, data = self._build_csr()
        if copy:
            return (
                array.array("q", indptr),
                array.array("i", indices),
                array.array("d", data),
            )
        return indptr, indices, data

    def solve(self) -> MatchResult:
        indptr, indices, data = self._build_csr()
        try:
            rows, cols, total = self._native.solve(
                self.n_rows, self._n_cols, indptr, indices, data
            )
        except _NativeNoPerfectMatchingError as exc:
            raise NoPerfectMatchingError(str(exc)) from exc
        except RuntimeError as exc:
            if "no complete matching" in str(exc).lower():
                raise NoPerfectMatchingError(str(exc)) from exc
            raise
        total_value: float | int
        if total == int(total):
            total_value = int(total)
        else:
            total_value = total
        return MatchResult(rows, cols, total_value)

    match = solve
    solve_exact = solve

    def assign(self) -> list[tuple[int, int]]:
        return self.solve().assignment

    def solve_pairs(self) -> list[tuple[int, int]]:
        return self.assign()

    __call__ = solve

    def __len__(self) -> int:
        return self.n_rows

    def __repr__(self) -> str:
        return (
            f"SparseBipartiteMatcher(n_rows={self.n_rows}, n_cols={self._n_cols}, "
            f"n_edges={self._n_edges})"
        )


def solve(
    n_rows: Any = None,
    n_cols: int | None = None,
    costs: Any = None,
    *,
    edges: Any = None,
    cost_matrix: Any = None,
    csr: Any = None,
    forbidden: tuple[Any, ...] | Any = _MISSING,
) -> MatchResult:
    matcher = SparseBipartiteMatcher(
        n_rows,
        n_cols,
        costs,
        edges=edges,
        cost_matrix=cost_matrix,
        csr=csr,
        forbidden=forbidden,
    )
    return matcher.solve()


def solve_csr(n_rows: int, n_cols: int, indptr, indices, data, **kwargs) -> MatchResult:
    return SparseBipartiteMatcher.from_csr(
        n_rows, n_cols, indptr, indices, data, **kwargs
    ).solve()


def solve_sparse(
    n_rows: int, n_cols: int, edges: Iterable[Any], **kwargs
) -> MatchResult:
    return SparseBipartiteMatcher.from_edges(n_rows, n_cols, edges, **kwargs).solve()


match = solve


def from_matrix(matrix: Any, **kwargs) -> SparseBipartiteMatcher:
    return SparseBipartiteMatcher.from_matrix(matrix, **kwargs)


def from_edges(n_rows: int, n_cols: int, edges: Iterable[Any], **kwargs):
    return SparseBipartiteMatcher.from_edges(n_rows, n_cols, edges, **kwargs)


def from_csr(n_rows: int, n_cols: int, indptr, indices, data, **kwargs):
    return SparseBipartiteMatcher.from_csr(n_rows, n_cols, indptr, indices, data, **kwargs)
