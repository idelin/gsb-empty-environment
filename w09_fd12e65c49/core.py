"""Public batched entropy-regularised optimal-transport API."""

from __future__ import annotations

import math
import numbers
import os

try:  # NumPy is optional; a pure list implementation covers its absence.
    import numpy as np
except Exception:  # pragma: no cover - minimal environments
    np = None

from . import _native
from ._reference import solve_batch_reference
from ._cost import CostMatrix
from ._types import (
    DualPotential,
    EntropyOTResult,
    MarginalError,
    OTResult,
    TransportCost,
    TransportPlan,
    TransportPlanResult,
    Wasserstein,
    WassersteinCost,
    marginal_error,
    transport_cost,
    wasserstein_cost,
)


_BALANCED_NAMES = {
    "balanced",
    "balance",
    "balanced_ot",
    "balancedot",
    "balanced-ot",
    "exact",
}
_UNBALANCED_NAMES = {
    "unbalanced",
    "unbalanced_kl",
    "unbalancedkl",
    "unbalanced-kl",
    "uot",
    "kl",
}


def _mode_kind(mode) -> str:
    if mode is None:
        return "balanced"
    if isinstance(mode, (BalancedOT, UnbalancedKL)):
        return mode.kind
    if isinstance(mode, str):
        key = mode.strip().lower().replace(" ", "_")
        if key in _BALANCED_NAMES:
            return "balanced"
        if key in _UNBALANCED_NAMES:
            return "unbalanced"
        raise ValueError(f"unsupported entropy-OT mode: {mode!r}")
    if hasattr(mode, "kind"):
        kind = str(mode.kind).lower()
        if "unbal" in kind or "kl" in kind:
            return "unbalanced"
        if "bal" in kind or "exact" in kind:
            return "balanced"
    if hasattr(mode, "mode"):
        return _mode_kind(mode.mode)
    raise ValueError(f"unsupported entropy-OT mode: {mode!r}")


def _first_not_none(*values, default=None):
    for value in values:
        if value is not None:
            return value
    return default


class BalancedOT:
    """Marker/configuration for hard balanced marginal constraints."""

    kind = "balanced"
    name = "balanced"
    mode = "balanced"

    def __init__(
        self,
        reg=None,
        *,
        epsilon=None,
        eps=None,
        blur=None,
        regularization=None,
        max_iter=None,
        tol=None,
        **kwargs,
    ):
        self.reg = _first_not_none(
            reg, epsilon, eps, blur, regularization, default=None
        )
        self.epsilon = self.eps = self.reg
        self.max_iter = max_iter
        self.tol = tol
        self.options = dict(kwargs)

    def solve(self, cost, a=None, b=None, **kwargs):
        reg = _first_not_none(kwargs.pop("reg", None), self.reg, default=None)
        return EntropyOT(
            reg=1.0 if reg is None else reg,
            mode=self,
            max_iter=_first_not_none(kwargs.pop("max_iter", None), self.max_iter, default=10000),
            tol=_first_not_none(kwargs.pop("tol", None), self.tol, default=1e-9),
            **kwargs,
        ).solve(cost, a, b)

    def __repr__(self):
        return f"BalancedOT(reg={self.reg!r})"


class UnbalancedKL:
    """KL-relaxed marginals with relaxation scales ``tau_a`` / ``tau_b``."""

    kind = "unbalanced"
    name = "unbalanced_kl"
    mode = "unbalanced_kl"

    def __init__(
        self,
        tau=1.0,
        *,
        tau_a=None,
        tau_b=None,
        relaxation=None,
        rho=None,
        reach=None,
        reg_m=None,
        reg_m_a=None,
        reg_m_b=None,
        marginal_reg=None,
        kl_reg=None,
        reg=None,
        epsilon=None,
        eps=None,
        max_iter=None,
        tol=None,
        **kwargs,
    ):
        base = _first_not_none(
            relaxation, rho, reach, reg_m, marginal_reg, kl_reg, tau,
            default=1.0,
        )
        self.tau = base
        self.tau_a = _first_not_none(tau_a, reg_m_a, base)
        self.tau_b = _first_not_none(tau_b, reg_m_b, base)
        self.relaxation = base
        self.rho = base
        self.reach = base
        self.reg_m = base
        self.reg_m_a = self.tau_a
        self.reg_m_b = self.tau_b
        self.reg = _first_not_none(reg, epsilon, eps, default=None)
        self.epsilon = self.eps = self.reg
        self.max_iter = max_iter
        self.tol = tol
        self.options = dict(kwargs)

    def solve(self, cost, a=None, b=None, **kwargs):
        reg = _first_not_none(kwargs.pop("reg", None), self.reg, default=None)
        return EntropyOT(
            reg=1.0 if reg is None else reg,
            mode=self,
            max_iter=_first_not_none(kwargs.pop("max_iter", None), self.max_iter, default=10000),
            tol=_first_not_none(kwargs.pop("tol", None), self.tol, default=1e-9),
            tau_a=_first_not_none(kwargs.pop("tau_a", None), self.tau_a),
            tau_b=_first_not_none(kwargs.pop("tau_b", None), self.tau_b),
            **kwargs,
        ).solve(cost, a, b)

    def __repr__(self):
        return (
            f"UnbalancedKL(tau_a={self.tau_a!r}, tau_b={self.tau_b!r}, "
            f"reg={self.reg!r})"
        )


def _is_array_like(value) -> bool:
    if isinstance(value, (str, bytes)):
        return False
    if isinstance(value, (numbers.Number, BalancedOT, UnbalancedKL)):
        return False
    if isinstance(value, (list, tuple)):
        return True
    if np is not None and isinstance(value, np.ndarray):
        return True
    return hasattr(value, "__array_interface__") or hasattr(value, "__array__")


class EntropyOT:
    """Batched entropy-regularised optimal transport solver.

    Parameters
    ----------
    reg, epsilon, eps, blur, regularization:
        Positive entropy regularisation coefficient.
    mode:
        ``"balanced"`` (default) or an :class:`UnbalancedKL` instance /
        ``"unbalanced"``.
    max_iter, tol:
        Iteration budget and marginal-residual stopping tolerance.
    use_native:
        Use the C kernel when available.  ``False`` selects the NumPy
        reference iteration.
    """

    def __init__(
        self,
        *args,
        reg=None,
        epsilon=None,
        eps=None,
        blur=None,
        regularization=None,
        entropy_regularization=None,
        mode=None,
        constraint=None,
        method=None,
        max_iter=None,
        tol=None,
        tau=None,
        tau_a=None,
        tau_b=None,
        relaxation=None,
        rho=None,
        reach=None,
        reg_m=None,
        reg_m_a=None,
        reg_m_b=None,
        marginal_reg=None,
        kl_reg=None,
        use_native=True,
        threads=None,
        **kwargs,
    ):
        self._bound_args = []
        mode = _first_not_none(mode, constraint, default=None)
        if mode is None and method is not None:
            try:
                if _mode_kind(method) in ("balanced", "unbalanced"):
                    mode = method
            except ValueError:
                mode = None
        explicit_reg = _first_not_none(
            reg, epsilon, eps, blur, regularization, entropy_regularization,
            default=None,
        )

        for arg in args:
            if isinstance(arg, (BalancedOT, UnbalancedKL)):
                mode = arg
            elif isinstance(arg, str) and arg.strip().lower() in (
                _BALANCED_NAMES | _UNBALANCED_NAMES
            ):
                mode = arg
            elif isinstance(arg, str):
                # Solver-method labels such as "sinkhorn" are not modes.
                continue
            elif isinstance(arg, numbers.Real) and not isinstance(arg, bool):
                explicit_reg = arg
            elif _is_array_like(arg) or arg is not None:
                self._bound_args.append(arg)
            else:
                self._bound_args.append(arg)

        kind = _mode_kind(mode)
        spec = mode if isinstance(mode, (BalancedOT, UnbalancedKL)) else None
        if spec is not None and explicit_reg is None:
            explicit_reg = spec.reg
        if spec is not None:
            max_iter = _first_not_none(max_iter, spec.max_iter)
            tol = _first_not_none(tol, spec.tol)
        max_iter = _first_not_none(max_iter, default=10000)
        tol = _first_not_none(tol, default=1e-9)

        if kind == "unbalanced":
            base_tau = _first_not_none(
                relaxation, rho, reach, reg_m, marginal_reg, kl_reg, tau,
                default=None,
            )
            if base_tau is None and spec is not None:
                base_tau = spec.tau
            if base_tau is None:
                base_tau = 1.0
            self.tau_a = _first_not_none(tau_a, reg_m_a, base_tau)
            self.tau_b = _first_not_none(tau_b, reg_m_b, base_tau)
            self.tau = base_tau
        else:
            self.tau_a = math.inf
            self.tau_b = math.inf
            self.tau = math.inf

        self.reg = 1.0 if explicit_reg is None else float(explicit_reg)
        self.regularization = self.reg
        self.epsilon = self.eps = self.blur = self.reg
        self.kind = kind
        self.mode = mode if mode is not None else kind
        self.max_iter = int(max_iter)
        self.tol = float(tol)
        self.use_native = bool(use_native)
        self.threads = threads
        self.options = dict(kwargs)
        self._last_result = None

    def _resolve_reg(self, value):
        if value is None:
            return self.reg
        if isinstance(value, (BalancedOT, UnbalancedKL)):
            return self.reg if value.reg is None else float(value.reg)
        return float(value)

    def solve(self, *args, **kwargs):
        if args:
            if len(args) >= 3:
                cost, a, b = args[0], args[1], args[2]
            elif len(args) == 2 and len(self._bound_args) >= 1:
                cost, a, b = self._bound_args[0], args[0], args[1]
            elif len(args) == 1 and len(self._bound_args) >= 2:
                cost, a, b = self._bound_args[0], self._bound_args[1], args[0]
            elif len(args) == 1:
                cost, a, b = args[0], None, None
            else:
                cost, a, b = args[0], args[1] if len(args) > 1 else None, None
        else:
            cost = a = b = None

        if cost is None and self._bound_args:
            if len(self._bound_args) >= 3:
                cost, a, b = self._bound_args[:3]
            elif len(self._bound_args) == 1:
                cost = self._bound_args[0]
        if cost is None:
            kw_cost = kwargs.pop("cost", None)
            if kw_cost is None:
                kw_cost = kwargs.pop("C", None)
            if kw_cost is not None:
                cost = kw_cost
        if a is None:
            a = _first_not_none(
                kwargs.pop("a", None),
                kwargs.pop("mu", None),
                kwargs.pop("alpha", None),
                kwargs.pop("weights_a", None),
                kwargs.pop("row_weights", None),
                kwargs.pop("p", None),
            )
        if b is None:
            b = _first_not_none(
                kwargs.pop("b", None),
                kwargs.pop("nu", None),
                kwargs.pop("beta", None),
                kwargs.pop("weights_b", None),
                kwargs.pop("col_weights", None),
                kwargs.pop("q", None),
            )
        if a is None and len(self._bound_args) >= 2:
            a = self._bound_args[1]
        if b is None and len(self._bound_args) >= 3:
            b = self._bound_args[2]
        if cost is None or a is None or b is None:
            raise ValueError("solve() requires cost, a and b")
        cost, a, b = _maybe_reorder_marginals_first(cost, a, b)

        reg = _first_not_none(
            kwargs.pop("reg", None),
            kwargs.pop("epsilon", None),
            kwargs.pop("eps", None),
            kwargs.pop("blur", None),
            kwargs.pop("regularization", None),
            default=self.reg,
        )
        mode = _first_not_none(
            kwargs.pop("mode", None),
            kwargs.pop("constraint", None),
            default=self.mode,
        )
        if isinstance(mode, str):
            try:
                _mode_kind(mode)
            except ValueError:
                mode = self.mode
        kind = _mode_kind(mode)
        spec = mode if isinstance(mode, (BalancedOT, UnbalancedKL)) else None
        if spec is not None and reg == self.reg and spec.reg is not None:
            reg = spec.reg
        max_iter_kw = kwargs.pop("max_iter", None)
        tol_kw = kwargs.pop("tol", None)
        max_iter = int(_first_not_none(
            max_iter_kw,
            spec.max_iter if spec is not None else None,
            default=self.max_iter,
        ))
        tol = float(_first_not_none(
            tol_kw,
            spec.tol if spec is not None else None,
            default=self.tol,
        ))

        if kind == "unbalanced":
            solve_tau_a = kwargs.pop("tau_a", None)
            solve_tau_b = kwargs.pop("tau_b", None)
            solve_tau = _first_not_none(
                kwargs.pop("relaxation", None),
                kwargs.pop("rho", None),
                kwargs.pop("reach", None),
                kwargs.pop("reg_m", None),
                kwargs.pop("reg_m_a", None),
                kwargs.pop("reg_m_b", None),
                kwargs.pop("marginal_reg", None),
                kwargs.pop("kl_reg", None),
                kwargs.pop("tau", None),
                spec.tau if spec is not None else None,
            )
            if solve_tau_a is None:
                solve_tau_a = (
                    spec.tau_a if spec is not None
                    else _first_not_none(solve_tau, self.tau_a)
                )
            if solve_tau_b is None:
                solve_tau_b = (
                    spec.tau_b if spec is not None
                    else _first_not_none(solve_tau, self.tau_b)
                )
            tau_a = _first_not_none(solve_tau_a, default=self.tau_a)
            tau_b = _first_not_none(solve_tau_b, default=self.tau_b)
        else:
            tau_a = tau_b = math.inf

        use_native = bool(kwargs.pop("use_native", self.use_native))
        threads = kwargs.pop("threads", self.threads)

        if np is None:
            from ._pure import solve_pure

            result = solve_pure(
                cost, a, b, reg, kind, tau_a, tau_b, max_iter, tol
            )
            self._last_result = result
            return result

        cost3, a2, b2, single = _prepare_inputs(cost, a, b, kind)
        _validate_parameters(reg, max_iter, tol, tau_a, tau_b, kind)
        if threads is None:
            threads = min(cost3.shape[0], max(1, os.cpu_count() or 1), 16)
        else:
            threads = max(1, min(int(threads), cost3.shape[0]))

        if use_native:
            result = self._solve_native(
                cost3, a2, b2, reg, kind, tau_a, tau_b,
                max_iter, tol, threads, single,
            )
            if result is not None:
                self._last_result = result
                return result

        result = self._solve_reference(
            cost3, a2, b2, reg, kind, tau_a, tau_b,
            max_iter, tol, single,
        )
        self._last_result = result
        return result

    __call__ = solve
    fit = solve
    run = solve
    compute = solve
    solve_batch = solve

    def transport_plan(self, *args, **kwargs):
        return self.solve(*args, **kwargs).plan

    def transport(self, *args, **kwargs):
        return self.solve(*args, **kwargs).plan

    def _solve_native(
        self, cost3, a2, b2, reg, kind, tau_a, tau_b,
        max_iter, tol, threads, single,
    ):
        lib, _ = _native.load()
        if lib is None:
            return None
        return _native_solve(
            lib, cost3, a2, b2, reg, kind, tau_a, tau_b,
            max_iter, tol, threads, single,
        )

    def _solve_reference(
        self, cost3, a2, b2, reg, kind, tau_a, tau_b,
        max_iter, tol, single,
    ):
        try:
            out = solve_batch_reference(
                cost3,
                a2,
                b2,
                reg,
                mode=kind,
                tau_a=tau_a,
                tau_b=tau_b,
                max_iter=max_iter,
                tol=tol,
            )
        except ValueError:
            raise
        plans, fs, gs, costs, rows, cols, iters, errors, converged = out
        if single:
            plan, f, g, rowsum, colsum = plans[0], fs[0], gs[0], rows[0], cols[0]
            costs_out = float(costs[0])
            iter_out = int(iters[0])
            err_out = float(errors[0])
            conv_out = bool(converged[0])
        else:
            plan, f, g, rowsum, colsum = plans, fs, gs, rows, cols
            costs_out = costs
            iter_out = int(np.max(iters)) if iters.size else 0
            err_out = float(np.max(errors)) if errors.size else 0.0
            conv_out = bool(np.all(converged))
        dual = DualPotential(
            f, g, reg, batched=not single, mode=kind,
            tau_a=None if kind == "balanced" else tau_a,
            tau_b=None if kind == "balanced" else tau_b,
        )
        result = EntropyOTResult(
            plan, dual, costs_out,
            marginal_error=err_out,
            row_marginals=rowsum,
            col_marginals=colsum,
            iterations=iter_out,
            converged=conv_out,
            batched=not single,
            mode=kind,
            cost_matrix=cost3[0] if single else cost3,
        )
        result.iteration_counts = np.asarray(iters)
        result.marginal_errors = np.asarray(errors)
        result.converged_each = np.asarray(converged)
        return result


def _prepare_inputs(cost, a, b, kind):
    try:
        c = np.asarray(cost, dtype=np.float64)
    except Exception as exc:
        raise ValueError("CostMatrix must be a numeric array") from exc
    if c.ndim == 2:
        single = True
        c3 = c[np.newaxis, ...]
    elif c.ndim == 3:
        single = False
        c3 = c
    else:
        raise ValueError(
            "CostMatrix must have shape (n, m) or (batch, n, m); "
            f"got ndim={c.ndim}"
        )
    B, n, m = c3.shape
    if B < 1 or n < 1 or m < 1:
        raise ValueError(f"invalid CostMatrix dimensions {(B, n, m)}")
    if np.isnan(c3).any():
        raise ValueError("CostMatrix contains NaN")
    if np.isneginf(c3).any():
        raise ValueError("CostMatrix contains -inf")

    a2 = _as_marginal(a, n, B, "a")
    b2 = _as_marginal(b, m, B, "b")
    if np.any(a2 < 0.0):
        raise ValueError("left marginal weights must be non-negative")
    if np.any(b2 < 0.0):
        raise ValueError("right marginal weights must be non-negative")
    if not np.all(np.isfinite(a2)):
        raise ValueError("left marginal weights must be finite")
    if not np.all(np.isfinite(b2)):
        raise ValueError("right marginal weights must be finite")

    if kind == "balanced":
        sa = np.sum(a2, axis=1)
        sb = np.sum(b2, axis=1)
        scale = np.maximum(1.0, np.maximum(np.abs(sa), np.abs(sb)))
        if np.any(np.abs(sa - sb) > 1e-6 * scale):
            idx = int(np.argmax(np.abs(sa - sb) / scale))
            raise ValueError(
                "balanced transport requires equal total mass on both sides; "
                f"batch element {idx} has sum(a)={sa[idx]!r}, sum(b)={sb[idx]!r}"
            )
    return c3, a2, b2, single


def _maybe_reorder_marginals_first(cost, a, b):
    """Accept both ``(cost, a, b)`` and ``(a, b, cost)`` call orders."""
    try:
        if np is not None:
            c_ndim = np.asarray(cost).ndim
            a_ndim = np.asarray(a).ndim
            b_ndim = np.asarray(b).ndim
            if (c_ndim == 1 and b_ndim >= 2) \
                    or (c_ndim == 2 and a_ndim == 1 and b_ndim >= 2) \
                    or (c_ndim <= 2 and a_ndim <= 2 and b_ndim == 3):
                return b, cost, a
        else:
            c_depth = _seq_depth(cost)
            a_depth = _seq_depth(a)
            b_depth = _seq_depth(b)
            if (c_depth == 1 and b_depth >= 2) \
                    or (c_depth == 2 and a_depth == 1 and b_depth >= 2) \
                    or (c_depth <= 2 and a_depth <= 2 and b_depth == 3):
                return b, cost, a
    except Exception:
        pass
    return cost, a, b


def _seq_depth(value, level=0):
    if not isinstance(value, (list, tuple)):
        return level
    if not value:
        return level + 1
    return _seq_depth(value[0], level + 1)


def _as_marginal(value, length, batch, name):
    try:
        arr = np.asarray(value, dtype=np.float64)
    except Exception as exc:
        raise ValueError(f"marginal {name!r} must be a numeric array") from exc
    if arr.ndim == 1:
        if arr.shape[0] != length:
            raise ValueError(
                f"marginal {name!r} has length {arr.shape[0]}, expected {length}"
            )
        return np.broadcast_to(arr[np.newaxis, :], (batch, length))
    if arr.ndim == 2:
        if arr.shape[1] != length:
            raise ValueError(
                f"marginal {name!r} has shape {arr.shape}, expected ({batch}, {length})"
            )
        if arr.shape[0] == batch:
            return arr
        if arr.shape[0] == 1:
            return np.broadcast_to(arr, (batch, length))
        raise ValueError(
            f"marginal {name!r} batch size {arr.shape[0]} does not match "
            f"CostMatrix batch size {batch}"
        )
    raise ValueError(
        f"marginal {name!r} must have shape ({length},) or ({batch}, {length}); "
        f"got {arr.shape}"
    )


def _validate_parameters(reg, max_iter, tol, tau_a, tau_b, kind):
    if not isinstance(reg, numbers.Real) or not math.isfinite(float(reg)) \
            or float(reg) <= 0.0:
        raise ValueError("regularisation must be a finite positive number")
    if int(max_iter) < 0:
        raise ValueError("max_iter must be non-negative")
    if not math.isfinite(float(tol)) or float(tol) < 0.0:
        raise ValueError("tol must be a finite non-negative number")
    if kind == "unbalanced":
        for label, value in (("tau_a", tau_a), ("tau_b", tau_b)):
            if value is None:
                continue
            v = float(value)
            if math.isnan(v) or v <= 0.0:
                raise ValueError(f"{label} must be positive")


def _ptr(array):
    return int(array.__array_interface__["data"][0])


def _element_strides(array):
    return tuple(int(s // array.itemsize) for s in array.strides)


def _native_solve(
    lib, cost3, a2, b2, reg, kind, tau_a, tau_b,
    max_iter, tol, threads, single,
):
    import ctypes

    B, n, m = cost3.shape
    plan3 = np.empty((B, n, m), dtype=np.float64)
    f3 = np.empty((B, n), dtype=np.float64)
    g3 = np.empty((B, m), dtype=np.float64)
    row3 = np.empty((B, n), dtype=np.float64)
    col3 = np.empty((B, m), dtype=np.float64)
    iters = np.empty(B, dtype=np.int32)
    errors = np.empty(B, dtype=np.float64)
    costs = np.empty(B, dtype=np.float64)

    cst = _element_strides(cost3)
    ast = _element_strides(a2)
    bst = _element_strides(b2)
    pst = _element_strides(plan3)
    fst = _element_strides(f3)
    gst = _element_strides(g3)
    rst = _element_strides(row3)
    cst_out = _element_strides(col3)

    dptr = ctypes.POINTER(ctypes.c_double)

    def dp(arr):
        return ctypes.cast(
            ctypes.c_void_p(_ptr(arr)), dptr
        )

    mode_code = 0 if kind == "balanced" else 1
    ta = math.inf if tau_a is None else float(tau_a)
    tb = math.inf if tau_b is None else float(tau_b)
    status = lib.eot_solve_batch(
        int(B), int(n), int(m),
        dp(cost3), cst[0], cst[1], cst[2],
        dp(a2), ast[0], ast[1],
        dp(b2), bst[0], bst[1],
        float(reg), mode_code, ta, tb,
        int(max_iter), float(tol),
        dp(plan3), pst[0], pst[1], pst[2],
        dp(f3), fst[0], fst[1],
        dp(g3), gst[0], gst[1],
        dp(row3), rst[0], rst[1],
        dp(col3), cst_out[0], cst_out[1],
        iters.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
        dp(errors), dp(costs),
        int(threads),
    )
    if status == 1:
        raise ValueError(str(lib.eot_error_string(status).decode()))
    if status == 2:
        raise ValueError(str(lib.eot_error_string(status).decode()))
    if status == 3:
        raise MemoryError(str(lib.eot_error_string(status).decode()))
    if status == 4:
        pass  # non-convergence is reported through the result object

    if kind == "balanced":
        conv_each = errors <= tol
    else:
        conv_each = iters < max_iter
    converged = bool(np.all(conv_each))

    if single:
        plan, f, g = plan3[0], f3[0], g3[0]
        rowsum, colsum = row3[0], col3[0]
        cost_out = float(costs[0])
        iter_out = int(iters[0])
        err_out = float(errors[0])
    else:
        plan, f, g = plan3, f3, g3
        rowsum, colsum = row3, col3
        cost_out = costs
        iter_out = int(np.max(iters)) if B else 0
        err_out = float(np.max(errors)) if B else 0.0

    dual = DualPotential(
        f, g, reg, batched=not single, mode=kind,
        tau_a=None if kind == "balanced" else ta,
        tau_b=None if kind == "balanced" else tb,
    )
    result = EntropyOTResult(
        plan, dual, cost_out,
        marginal_error=err_out,
        row_marginals=rowsum,
        col_marginals=colsum,
        iterations=iter_out,
        converged=converged,
        batched=not single,
        mode=kind,
        cost_matrix=cost3[0] if single else cost3,
    )
    result.iteration_counts = iters
    result.marginal_errors = errors
    result.converged_each = conv_each
    return result


def sinkhorn(
    cost=None,
    a=None,
    b=None,
    reg=None,
    *,
    epsilon=None,
    eps=None,
    blur=None,
    regularization=None,
    mode="balanced",
    max_iter=None,
    tol=None,
    tau=None,
    tau_a=None,
    tau_b=None,
    use_native=True,
    threads=None,
    **kwargs,
):
    """Solve one or a batch of entropy-regularised transport problems."""
    return EntropyOT(
        reg=reg,
        epsilon=epsilon,
        eps=eps,
        blur=blur,
        regularization=regularization,
        mode=mode,
        max_iter=max_iter,
        tol=tol,
        tau=tau,
        tau_a=tau_a,
        tau_b=tau_b,
        use_native=use_native,
        threads=threads,
        **kwargs,
    ).solve(cost, a, b)


def sinkhorn_balanced(*args, **kwargs):
    """Balanced-marginal convenience entry point."""
    kwargs.setdefault("mode", BalancedOT())
    return sinkhorn(*args, **kwargs)


def sinkhorn_unbalanced(
    *args,
    reg_m=None,
    tau=None,
    tau_a=None,
    tau_b=None,
    reg_m_a=None,
    reg_m_b=None,
    **kwargs,
):
    """KL-relaxed convenience entry point (POT-style ``reg_m`` alias)."""
    mode = kwargs.pop("mode", None)
    if mode is None:
        mode = UnbalancedKL(
            tau=_first_not_none(reg_m, tau, default=1.0),
            tau_a=_first_not_none(tau_a, reg_m_a),
            tau_b=_first_not_none(tau_b, reg_m_b),
        )
    return sinkhorn(*args, mode=mode, **kwargs)


def transport_plan(*args, **kwargs):
    return sinkhorn(*args, **kwargs).plan


entropy_ot = sinkhorn
entropy_ot_sinkhorn = sinkhorn
sinkhorn_ot = sinkhorn
solve = sinkhorn
solve_ot = sinkhorn
batched_sinkhorn = sinkhorn
solve_batch = sinkhorn
optimal_transport = sinkhorn
entropy_regularized_ot = sinkhorn
balanced_sinkhorn = sinkhorn_balanced
unbalanced_sinkhorn = sinkhorn_unbalanced
sinkhorn_knopp = sinkhorn
sinkhorn_entropic = sinkhorn

Sinkhorn = EntropyOT
SinkhornOT = EntropyOT
EntropicOT = EntropyOT
EntropyRegularizedOT = EntropyOT
OT = EntropyOT

__all__ = [
    "BalancedOT",
    "UnbalancedKL",
    "EntropyOT",
    "Sinkhorn",
    "SinkhornOT",
    "EntropicOT",
    "EntropyRegularizedOT",
    "OT",
    "TransportPlan",
    "TransportPlanResult",
    "EntropyOTResult",
    "OTResult",
    "DualPotential",
    "CostMatrix",
    "WassersteinCost",
    "Wasserstein",
    "TransportCost",
    "MarginalError",
    "marginal_error",
    "transport_cost",
    "wasserstein_cost",
    "sinkhorn",
    "sinkhorn_balanced",
    "sinkhorn_unbalanced",
    "balanced_sinkhorn",
    "unbalanced_sinkhorn",
    "sinkhorn_knopp",
    "sinkhorn_entropic",
    "transport_plan",
    "entropy_ot",
    "entropy_ot_sinkhorn",
    "sinkhorn_ot",
    "solve",
    "solve_ot",
    "solve_batch",
    "batched_sinkhorn",
    "optimal_transport",
    "entropy_regularized_ot",
]

