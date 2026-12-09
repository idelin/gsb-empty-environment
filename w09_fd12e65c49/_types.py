"""Public value objects returned by the entropy-OT solvers."""

from __future__ import annotations

import math
from typing import Any, Iterator


def _np():
    try:
        import numpy as np
    except Exception:  # pragma: no cover - optional dependency
        return None
    return np


class WassersteinCost(float):
    """A float-compatible transport cost carrying descriptive aliases."""

    def __new__(cls, value: float = 0.0, cost=None):
        if cost is not None:
            value = transport_cost(value, cost)
        obj = float.__new__(cls, float(value))
        obj.value = float(value)
        obj.cost = float(value)
        obj.wasserstein = float(value)
        return obj

    @property
    def total(self) -> float:
        return float(self)


TransportCost = WassersteinCost
Wasserstein = WassersteinCost


def _make_cost_vector(values):
    np = _np()
    if np is None:
        return [float(v) for v in values]

    class _CostVector(np.ndarray):
        def __new__(cls, vals):
            obj = np.asarray(vals, dtype=np.float64).view(cls)
            obj.value = float(np.sum(obj))
            obj.total = float(np.sum(obj))
            obj.wasserstein = obj
            obj.cost = obj
            return obj

        def __array_finalize__(self, obj):
            if obj is None:
                return
            self.value = float(np.sum(self))
            self.total = float(np.sum(self))
            self.wasserstein = self
            self.cost = self

        def __float__(self):
            return float(np.sum(self))

    return _CostVector(values)


class MarginalError(float):
    """Marginal residual, with separate row and column components.

    ``MarginalError(plan, a, b)`` computes the maximum absolute row/column
    residual.  A scalar can also be supplied directly.
    """

    def __new__(
        cls,
        plan: Any = None,
        a: Any = None,
        b: Any = None,
        *,
        row: float | None = None,
        col: float | None = None,
        value: float | None = None,
    ):
        if value is None:
            if row is not None or col is not None:
                value = max(
                    abs(float(row or 0.0)),
                    abs(float(col or 0.0)),
                )
            elif plan is not None and a is not None and b is not None:
                row_v, col_v = _marginal_parts(plan, a, b)
                row = row_v
                col = col_v
                value = max(row_v, col_v)
            elif plan is not None and isinstance(plan, (int, float)):
                value = float(plan)
            else:
                value = 0.0
        obj = float.__new__(cls, float(value))
        obj.value = float(value)
        obj.row = float(row) if row is not None else float(value)
        obj.col = float(col) if col is not None else float(value)
        obj.max = float(value)
        return obj

    @property
    def error(self) -> float:
        return float(self)

def _marginal_parts(plan, a, b):
    np = _np()
    if np is None:
        return _marginal_parts_list(plan, a, b)
    plan = np.asarray(plan, dtype=np.float64)
    a = np.asarray(a, dtype=np.float64)
    b = np.asarray(b, dtype=np.float64)
    if plan.ndim == 3:
        row = plan.sum(axis=2)
        col = plan.sum(axis=1)
        row_err = np.max(np.abs(row - a)) if a.ndim == 2 else 0.0
        col_err = np.max(np.abs(col - b)) if b.ndim == 2 else 0.0
        return float(row_err), float(col_err)
    row = plan.sum(axis=1)
    col = plan.sum(axis=0)
    return (
        float(np.max(np.abs(row - a))),
        float(np.max(np.abs(col - b))),
    )


def _marginal_parts_list(plan, a, b):
    def vec_sum(row):
        return sum(row)

    if isinstance(plan[0][0], (list, tuple)):
        max_row = 0.0
        max_col = 0.0
        for pb, ab, bb in zip(plan, a, b):
            row = [vec_sum(r) for r in pb]
            col = [sum(r[j] for r in pb) for j in range(len(pb[0]))]
            max_row = max(max_row, max(abs(x - y) for x, y in zip(row, ab)))
            max_col = max(max_col, max(abs(x - y) for x, y in zip(col, bb)))
        return float(max_row), float(max_col)
    row = [vec_sum(r) for r in plan]
    col = [sum(r[j] for r in plan) for j in range(len(plan[0]))]
    return (
        float(max(abs(x - y) for x, y in zip(row, a))),
        float(max(abs(x - y) for x, y in zip(col, b))),
    )


class DualPotential:
    """Dual potentials for the multiplicative transport factorization.

    For both balanced and unbalanced problems the returned convention is

        P_ij = exp((f_i + g_j - C_ij) / reg).

    The corresponding scaling vectors are ``u = exp(f / reg)`` and
    ``v = exp(g / reg)``.
    """

    __slots__ = ("f", "g", "reg", "batched", "mode", "tau_a", "tau_b")

    def __init__(
        self,
        f,
        g,
        reg: float = 1.0,
        *,
        batched: bool = False,
        mode: str = "balanced",
        tau_a: float | None = None,
        tau_b: float | None = None,
    ):
        self.f = f
        self.g = g
        self.reg = float(reg)
        self.batched = bool(batched)
        self.mode = mode
        self.tau_a = tau_a
        self.tau_b = tau_b

    @property
    def alpha(self):
        return self.f

    @property
    def beta(self):
        return self.g

    @property
    def left(self):
        return self.f

    @property
    def right(self):
        return self.g

    @property
    def row(self):
        return self.f

    @property
    def col(self):
        return self.g

    @property
    def row_potential(self):
        return self.f

    @property
    def col_potential(self):
        return self.g

    @property
    def phi(self):
        return self.f

    @property
    def psi(self):
        return self.g

    @property
    def potential(self):
        return (self.f, self.g)

    @property
    def potentials(self):
        return (self.f, self.g)

    @property
    def u(self):
        np = _np()
        if np is None:
            return _safe_exp_list(self.f, self.reg)
        with np.errstate(over="ignore", under="ignore", invalid="ignore"):
            return np.exp(np.asarray(self.f, dtype=np.float64) / self.reg)

    @property
    def v(self):
        np = _np()
        if np is None:
            return _safe_exp_list(self.g, self.reg)
        with np.errstate(over="ignore", under="ignore", invalid="ignore"):
            return np.exp(np.asarray(self.g, dtype=np.float64) / self.reg)

    @property
    def scalings(self):
        return (self.u, self.v)

    def __iter__(self):
        yield self.f
        yield self.g

    def __len__(self):
        return 2

    def __getitem__(self, index):
        if index in (0, "f", "alpha", "left", "row"):
            return self.f
        if index in (1, "g", "beta", "right", "col"):
            return self.g
        if index == "u":
            return self.u
        if index == "v":
            return self.v
        raise IndexError(index)

    def __repr__(self):
        return (
            f"DualPotential(reg={self.reg!r}, batched={self.batched!r}, "
            f"mode={self.mode!r})"
        )


def _safe_exp_list(value, reg):
    if isinstance(value, (list, tuple)):
        return [_safe_exp_list(item, reg) for item in value]
    try:
        return math.exp(value / reg) if math.isfinite(value) else (
            0.0 if value == -math.inf else math.inf
        )
    except (OverflowError, ValueError):
        return math.inf


class TransportPlan:
    """Transport plan and its associated dual/cost information.

    The object intentionally behaves like its matrix for common array
    operations (``shape``, ``sum``, indexing, ``np.asarray`` and ``@``), while
    also exposing the named fields used by the reference API.
    """

    __array_priority__ = 1000

    def __init__(
        self,
        matrix,
        dual: DualPotential | None = None,
        cost: float | None = None,
        *,
        marginal_error: float | None = None,
        row_marginals=None,
        col_marginals=None,
        iterations: int = 0,
        converged: bool = True,
        batched: bool = False,
        mode: str = "balanced",
        cost_matrix=None,
    ):
        self.matrix = matrix
        self.dual = dual
        if cost is not None:
            try:
                has_nested = hasattr(cost, "__len__") and not isinstance(
                    cost, (str, bytes)
                )
                if has_nested and not isinstance(cost, WassersteinCost):
                    self._cost = _make_cost_vector(cost)
                else:
                    self._cost = WassersteinCost(float(cost))
            except TypeError:
                self._cost = WassersteinCost(float(cost))
        else:
            self._cost = WassersteinCost(0.0)
        self._marginal_error = MarginalError(
            0.0 if marginal_error is None else marginal_error
        )
        self.row_marginals = row_marginals
        self.col_marginals = col_marginals
        self.iterations = int(iterations)
        self.converged = bool(converged)
        self.batched = bool(batched)
        self.mode = mode
        self.cost_matrix = cost_matrix

    @property
    def plan(self):
        return self.matrix

    @property
    def transport(self):
        return self.matrix

    @property
    def transport_plan(self):
        return self.matrix

    @property
    def transport_matrix(self):
        return self.matrix

    @property
    def P(self):
        return self.matrix

    @property
    def pi(self):
        return self.matrix

    @property
    def dual_potential(self):
        return self.dual

    @property
    def potentials(self):
        return self.dual

    @property
    def cost(self):
        return self._cost

    @property
    def wasserstein(self):
        return self._cost

    @property
    def wasserstein_cost(self):
        return self._cost

    @property
    def transport_cost(self):
        return self._cost

    @property
    def wasserstein_distance(self):
        return self._cost

    @property
    def dual_potentials(self):
        return self.dual

    @property
    def total_mass(self):
        if self.row_marginals is None:
            return 0.0
        row = self.row_marginals
        if hasattr(row, "sum"):
            return float(row.sum())
        return float(sum(sum(item) if isinstance(item, (list, tuple)) else item
                         for item in row))

    @property
    def value(self):
        return getattr(self._cost, "value", self._cost)

    @property
    def total_cost(self):
        return float(self._cost)

    @property
    def costs(self):
        return self._cost

    @property
    def marginal_error(self):
        return self._marginal_error

    @property
    def marginals(self):
        return (self.row_marginals, self.col_marginals)

    @property
    def f(self):
        return self.dual.f if self.dual is not None else None

    @property
    def g(self):
        return self.dual.g if self.dual is not None else None

    @property
    def u(self):
        return self.dual.u if self.dual is not None else None

    @property
    def v(self):
        return self.dual.v if self.dual is not None else None

    @property
    def shape(self):
        return self.matrix.shape

    @property
    def size(self):
        return self.matrix.size

    @property
    def ndim(self):
        return self.matrix.ndim

    @property
    def dtype(self):
        return getattr(self.matrix, "dtype", None)

    def __array__(self, dtype=None, copy=None):
        np = _np()
        if np is None:
            return self.matrix
        result = np.asarray(self.matrix, dtype=dtype)
        if copy:
            result = result.copy()
        return result

    def __len__(self):
        return len(self.matrix)

    def __getitem__(self, item):
        return self.matrix[item]

    def __setitem__(self, item, value):
        self.matrix[item] = value

    def __iter__(self):
        return iter(self.matrix)

    def __matmul__(self, other):
        return self.matrix @ other

    def __rmatmul__(self, other):
        return other @ self.matrix

    def __add__(self, other):
        return self.matrix + other

    def __radd__(self, other):
        return other + self.matrix

    def __sub__(self, other):
        return self.matrix - other

    def __rsub__(self, other):
        return other - self.matrix

    def __mul__(self, other):
        return self.matrix * other

    def __rmul__(self, other):
        return other * self.matrix

    def __truediv__(self, other):
        return self.matrix / other

    def __neg__(self):
        return -self.matrix

    def __getattr__(self, name):
        if name.startswith("_"):
            raise AttributeError(name)
        try:
            matrix = object.__getattribute__(self, "matrix")
        except AttributeError:
            raise AttributeError(name) from None
        return getattr(matrix, name)

    def to_tuple(self):
        return (self.matrix, self.dual, self._cost)

    def as_tuple(self):
        return self.to_tuple()

    def __repr__(self):
        return (
            f"TransportPlan(shape={getattr(self.matrix, 'shape', None)}, "
            f"cost={float(self._cost)!r}, "
            f"marginal_error={float(self._marginal_error)!r}, "
            f"iterations={self.iterations}, converged={self.converged})"
        )


class EntropyOTResult(TransportPlan):
    """The public solver result.

    In addition to all :class:`TransportPlan` fields it is unpackable as
    ``plan, dual_potential, wasserstein_cost = result``.
    """

    def __iter__(self) -> Iterator[Any]:
        yield self.matrix
        yield self.dual
        yield self._cost

    def __len__(self):
        return len(self.matrix)


OTResult = EntropyOTResult
TransportPlanResult = EntropyOTResult


def marginal_error(plan, a, b) -> MarginalError:
    return MarginalError(plan, a, b)


def transport_cost(plan, cost) -> WassersteinCost:
    np = _np()
    if np is None:
        return WassersteinCost(_cost_list(plan, cost))
    p = np.asarray(plan, dtype=np.float64)
    c = np.asarray(cost, dtype=np.float64)
    finite = np.isfinite(c)
    with np.errstate(invalid="ignore", over="ignore"):
        value = np.sum(np.where(finite, p * c, 0.0))
    return WassersteinCost(float(value))


def wasserstein_cost(plan, cost) -> WassersteinCost:
    return transport_cost(plan, cost)


def _cost_list(plan, cost):
    total = 0.0
    if isinstance(plan[0], (list, tuple)):
        for prow, crow in zip(plan, cost):
            total += _cost_list(prow, crow)
        return total
    for p, c in zip(plan, cost):
        if p and math.isfinite(c):
            total += p * c
    return total

