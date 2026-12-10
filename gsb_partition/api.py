"""Python adapter for the native GSB balanced graph partitioner.

The adapter accepts the common graph representations used by Python hosts:

* edge records: ``[(u, v), ...]`` or ``[(u, v, weight), ...]`` (also numpy
  ``(E, 2)`` / ``(E, 3)`` arrays and COO/CSR/CSC sparse matrices);
* adjacency lists: ``[[nb, ...], ...]`` or
  ``[[(nb, weight), ...], ...]`` (symmetric representations are canonicalised
  to each undirected edge once);
* parallel flat arrays ``(eu, ev, ew)`` (buffer objects / lists);
* mapping/object graph containers with ``edges`` / ``adjacency`` / ``n``
  attributes.

The default return value is a :class:`PartitionLabels` list subclass (plain
Python ints, indexed by vertex id) carrying ``cut_weight`` and
``part_weights`` metadata.
"""

from __future__ import annotations

import os
import sys
import time
from typing import Any, Optional, Sequence

__version__ = "1.0.0"

_NATIVE = None
_NATIVE_ERROR: Optional[str] = None
_AUTOBUILD_TRIED = False


def _load_native():
    global _NATIVE, _NATIVE_ERROR, _AUTOBUILD_TRIED
    if _NATIVE is not None:
        return _NATIVE
    try:
        from . import _gsb_native as native  # type: ignore

        _NATIVE = native
        return _NATIVE
    except Exception as exc:  # pragma: no cover - environment dependent
        _NATIVE_ERROR = repr(exc)

    # Best-effort in-place build when the prebuilt extension cannot be loaded.
    if not _AUTOBUILD_TRIED:
        _AUTOBUILD_TRIED = True
        try:
            import subprocess

            here = os.path.dirname(os.path.abspath(__file__))
            root = os.path.dirname(here)
            setup_py = os.path.join(root, "setup.py")
            if os.path.exists(setup_py):
                subprocess.run(
                    [sys.executable, setup_py, "build_ext", "--inplace"],
                    cwd=root,
                    check=False,
                    capture_output=True,
                    timeout=600,
                )
                from . import _gsb_native as native  # type: ignore

                _NATIVE = native
                _NATIVE_ERROR = None
                return _NATIVE
        except Exception as exc:  # pragma: no cover
            _NATIVE_ERROR = f"{_NATIVE_ERROR}; autobuild failed: {exc!r}"

    raise RuntimeError(
        "gsb_partition native extension '_gsb_native' is unavailable "
        f"({_NATIVE_ERROR}). Build it with `python setup.py build_ext --inplace` "
        "or run `bash build_native.sh`."
    )


class PartitionLabels(list):
    """List of per-vertex partition ids with partitioning metadata."""

    def __init__(self, seq=(), *, k: int = 0, cut_weight: int = 0,
                 part_weights: Optional[Sequence[int]] = None,
                 max_deviation: float = 0.0, balanced: bool = True,
                 solve_seconds: float = 0.0, seed: int = 0):
        super().__init__(seq)
        self.k = k
        self.cut_weight = int(cut_weight)
        self.part_weights = [int(x) for x in (part_weights or [])]
        self.max_deviation = float(max_deviation)
        self.balanced = bool(balanced)
        self.solve_seconds = float(solve_seconds)
        self.seed = int(seed)
        # Convenience aliases used by different host conventions.
        self.assignment = self
        self.labels = self


class PartitionResult:
    """Rich result object returned when ``return_result=True``."""

    def __init__(self, labels: PartitionLabels):
        self.labels = labels
        self.assignment = labels
        self.k = labels.k
        self.cut_weight = labels.cut_weight
        self.part_weights = labels.part_weights
        self.max_deviation = labels.max_deviation
        self.balanced = labels.balanced
        self.solve_seconds = labels.solve_seconds
        self.seed = labels.seed

    def __iter__(self):
        return iter(self.labels)

    def __len__(self):
        return len(self.labels)

    def __getitem__(self, item):
        return self.labels[item]

    def __repr__(self):
        return (
            f"PartitionResult(n={len(self.labels)}, k={self.k}, "
            f"cut_weight={self.cut_weight}, max_deviation={self.max_deviation:.4f}, "
            f"balanced={self.balanced}, seconds={self.solve_seconds:.4f})"
        )


class GraphPartitioner:
    """Configurable partitioner with a stable object-oriented interface."""

    def __init__(self, k: int = 4, imbalance: float = 0.03, seed: int = 20261211,
                 trials: int = 1, **kwargs: Any):
        self.k = int(k)
        self.imbalance = float(imbalance)
        self.seed = int(seed)
        self.trials = int(trials)
        self.extra = kwargs

    def partition(self, graph: Any, **kwargs: Any) -> PartitionLabels:
        params = dict(self.extra)
        params.update(kwargs)
        params.setdefault("k", self.k)
        params.setdefault("imbalance", self.imbalance)
        params.setdefault("seed", self.seed)
        params.setdefault("trials", self.trials)
        return partition_graph(graph, **params)

    def __call__(self, graph: Any, **kwargs: Any) -> PartitionLabels:
        return self.partition(graph, **kwargs)


_K_KEYS = ("k", "K", "num_parts", "nparts", "n_partitions", "num_partitions",
           "n_parts", "partitions", "num_clusters", "cluster_count")
_SEED_KEYS = ("seed", "random_seed", "rng_seed", "random_state")
_TOL_KEYS = ("imbalance", "balance_tol", "tol", "max_imbalance", "balance_tolerance")
_TRIAL_KEYS = ("trials", "restarts", "pipeline_trials", "num_trials")
_N_KEYS = ("n", "num_vertices", "n_vertices", "vertex_count", "num_nodes", "nodes")
_VW_KEYS = ("vertex_weights", "vweights", "node_weights", "vw", "vertex_weight")
_EW_KEYS = ("edge_weights", "edge_weight", "weights", "ew", "edge_w")
_GRAPH_KEYS = ("graph", "adjacency", "adj", "edges", "edge_list", "edge_records",
               "edge_array", "G", "g", "matrix", "csr", "graph_data")


def _pop(kwargs: dict, keys: Sequence[str], default: Any = None) -> Any:
    for key in keys:
        if key in kwargs and kwargs[key] is not None:
            return kwargs.pop(key)
    return default


def _is_scalar(value: Any) -> bool:
    if isinstance(value, bool):
        return True
    if isinstance(value, (int, float)):
        return True
    return hasattr(value, "__index__") or hasattr(value, "item")


def _is_numpy(value: Any) -> bool:
    return type(value).__module__ == "numpy" and hasattr(value, "shape")


def _sum_weights(weights: Any, n: int) -> int:
    if weights is None:
        return int(n)
    if _is_numpy(weights):
        try:
            return int(weights.sum())
        except Exception:
            return int(sum(int(x) for x in weights))
    try:
        return int(sum(weights))
    except Exception:
        return int(n)


def _sparse_to_arrays(graph: Any, edge_weights: Any):
    """Convert scipy sparse matrices to contiguous COO arrays."""
    coo = graph.tocoo() if hasattr(graph, "tocoo") else graph
    eu = coo.row
    ev = coo.col
    if edge_weights is not None:
        ew = edge_weights
    else:
        ew = coo.data
    n = int(graph.shape[0]) if getattr(graph, "shape", None) is not None else None
    return eu, ev, ew, n


def _numpy_edge_array(graph: Any, edge_weights: Any):
    import numpy as np  # lazy: numpy is optional for the stdlib path

    arr = graph
    if arr.ndim == 2 and arr.shape[1] in (2, 3):
        eu = _as_id_column(arr[:, 0], np)
        ev = _as_id_column(arr[:, 1], np)
        if edge_weights is not None:
            ew = edge_weights
        elif arr.shape[1] == 3:
            ew = np.ascontiguousarray(arr[:, 2])
        else:
            ew = None
        return eu, ev, ew, None
    if arr.ndim == 1 and edge_weights is not None:
        return None, None, edge_weights, None
    raise ValueError(
        "numpy graph must be an (E, 2) or (E, 3) edge array, or pass "
        "eu/ev/ew arrays explicitly"
    )


def _as_id_column(column: Any, np: Any):
    """Contiguous int32 id column when the id range fits, else keep dtype."""
    col = np.ascontiguousarray(column)
    if col.dtype != np.int32:
        try:
            if int(col.max()) <= 2_000_000_000 and int(col.min()) >= 0:
                col = col.astype(np.int32, copy=False)
        except (ValueError, TypeError):
            pass
    return col


def _graph_from_mapping(graph: dict):
    for key in ("edges", "edge_list", "edge_records", "edge_array"):
        if key in graph and graph[key] is not None:
            return ("edge_list", graph[key], graph.get("n") or graph.get("num_vertices"))
    for key in ("adjacency", "adj", "neighbors", "adj_list"):
        if key in graph and graph[key] is not None:
            return ("adjacency", graph[key], graph.get("n") or graph.get("num_vertices"))
    if {"offsets", "indices"}.issubset(graph.keys()) or {"indptr", "indices"}.issubset(
        graph.keys()
    ):
        return ("csr", graph, graph.get("n"))
    raise ValueError(f"unrecognised graph mapping keys: {list(graph.keys())[:12]}")


def _graph_from_object(graph: Any):
    for key in ("edges", "edge_list", "edge_records"):
        value = getattr(graph, key, None)
        if value is not None:
            n = getattr(graph, "n", None) or getattr(graph, "num_vertices", None)
            return ("edge_list", value, n)
    for key in ("adjacency", "adj", "adj_list"):
        value = getattr(graph, key, None)
        if value is not None:
            n = getattr(graph, "n", None) or getattr(graph, "num_vertices", None)
            return ("adjacency", value, n)
    if hasattr(graph, "tocsr"):
        return ("sparse", graph, None)
    raise ValueError(f"cannot extract edges/adjacency from graph object {type(graph)!r}")


def _classify_sequence(graph: Sequence, n: Optional[int]):
    """Decide whether a generic sequence is an edge list or adjacency list."""
    if len(graph) == 0:
        # Empty graph: treat as adjacency when n matches, otherwise edge list.
        return ("adjacency" if n is not None else "edge_list", graph, n)
    first = graph[0]
    if isinstance(first, (list, tuple)):
        if len(first) >= 1 and isinstance(first[0], (list, tuple)):
            return ("adjacency", graph, n)  # weighted adjacency rows
        if len(first) in (2, 3) and all(_is_scalar(x) for x in first):
            return ("edge_list", graph, n)
        return ("adjacency", graph, n)
    if _is_scalar(first):
        # A row of neighbour ids only makes sense as part of an adjacency list;
        # the outer sequence itself is the adjacency.
        return ("adjacency", graph, n)
    return ("adjacency", graph, n)


def _resolve_plan(args: tuple, kwargs: dict):
    k = _pop(kwargs, _K_KEYS, None)
    seed = _pop(kwargs, _SEED_KEYS, 20261211)
    imbalance = _pop(kwargs, _TOL_KEYS, 0.03)
    trials = _pop(kwargs, _TRIAL_KEYS, 1)
    n = _pop(kwargs, _N_KEYS, None)
    vertex_weights = _pop(kwargs, _VW_KEYS, None)
    edge_weights = _pop(kwargs, _EW_KEYS, None)
    return_result = bool(_pop(kwargs, ("return_result", "as_result", "rich"), False))

    pos = list(args)
    graph: Any = None
    if pos and isinstance(pos[0], int) and not isinstance(pos[0], bool):
        n = n if n is not None else pos[0]
        rest = pos[1:]
        if rest:
            graph = rest[0]
        if k is None and len(rest) >= 2 and isinstance(rest[1], int):
            k = rest[1]
    elif pos:
        graph = pos[0]
        if k is None and len(pos) >= 2 and isinstance(pos[1], int) and not isinstance(
            pos[1], bool
        ):
            k = pos[1]

    # Convenience: partition((n, edges), k)
    if (
        graph is not None
        and isinstance(graph, (tuple, list))
        and len(graph) == 2
        and isinstance(graph[0], int)
        and not isinstance(graph[0], bool)
        and hasattr(graph[1], "__len__")
    ):
        if n is None:
            n = graph[0]
        graph = graph[1]

    if graph is None:
        graph = _pop(kwargs, _GRAPH_KEYS, None)

    # Any leftover kwargs are ignored by the native path but kept harmless.
    if k is None:
        k = 4
    k = int(k)
    if k < 1:
        raise ValueError("k (number of partitions) must be a positive integer")
    imbalance = float(imbalance)
    if not (0.0 < imbalance < 1.0):
        imbalance = 0.03
    seed = int(seed)
    trials = max(1, int(trials))
    if n is not None:
        n = int(n)

    mode = "arrays"
    native_args: tuple

    # --- Explicit flat arrays: partition_graph(n, k, eu, ev, ew, ...) style is
    # handled by callers; here edge_weights + separate eu/ev may arrive via
    # kwargs `eu`/`ev`. ---
    eu_kw = kwargs.pop("eu", None)
    ev_kw = kwargs.pop("ev", None)
    if eu_kw is not None and ev_kw is not None:
        ew_arr = edge_weights if edge_weights is not None else None
        if ew_arr is None:
            ew_arr = [1] * len(eu_kw) if not _is_numpy(eu_kw) else None
        if n is None:
            n = int(max(max(eu_kw), max(ev_kw)) + 1) if len(eu_kw) else 0
        native_args = (n, k, seed, imbalance, trials, eu_kw, ev_kw, ew_arr,
                       vertex_weights)
        return "arrays", native_args, return_result

    if graph is None:
        raise ValueError(
            "partition_graph requires a graph (edge list, adjacency list, "
            "numpy/scipy matrix, or eu/ev/ew arrays)"
        )

    # scipy sparse
    if hasattr(graph, "tocsr") or hasattr(graph, "tocoo"):
        eu, ev, ew_arr, n_sp = _sparse_to_arrays(graph, edge_weights)
        if n is None:
            n = n_sp
        native_args = (n, k, seed, imbalance, trials, eu, ev, ew_arr,
                       vertex_weights)
        return "arrays", native_args, return_result

    # numpy array
    if _is_numpy(graph):
        eu, ev, ew_arr, n_sp = _numpy_edge_array(graph, edge_weights)
        if eu is None:
            # 1-D weights-like array with separate edge_weights is unsupported;
            # fall through to sequence handling.
            pass
        else:
            if n is None and getattr(graph, "ndim", 0) == 2:
                n = int(max(int(eu.max()), int(ev.max())) + 1)
            native_args = (n, k, seed, imbalance, trials, eu, ev, ew_arr,
                           vertex_weights)
            return "arrays", native_args, return_result

    # mapping / custom object
    if isinstance(graph, dict):
        kind, data, n_map = _graph_from_mapping(graph)
        if n is None:
            n = n_map
        if kind == "edge_list":
            if edge_weights is not None:
                eu, ev, ew_arr = _split_edge_rows(data, edge_weights)
                native_args = (n, k, seed, imbalance, trials, eu, ev, ew_arr,
                               vertex_weights)
                return "arrays", native_args, return_result
            native_args = (data, n or 0, k, seed, imbalance, trials,
                           vertex_weights)
            return "edge_list", native_args, return_result
        if kind == "adjacency":
            native_args = (data, n or 0, k, seed, imbalance, trials,
                           vertex_weights)
            return "adjacency", native_args, return_result
        if kind == "csr":
            eu, ev, ew_arr, n_csr = _csr_mapping_to_arrays(data, edge_weights)
            if n is None:
                n = n_csr
            native_args = (n, k, seed, imbalance, trials, eu, ev, ew_arr,
                           vertex_weights)
            return "arrays", native_args, return_result

    if not isinstance(graph, (list, tuple)) and hasattr(graph, "edges"):
        kind, data, n_obj = _graph_from_object(graph)
        if n is None:
            n = n_obj
        if kind == "edge_list":
            native_args = (data, n or 0, k, seed, imbalance, trials,
                           vertex_weights)
            return "edge_list", native_args, return_result
        if kind == "adjacency":
            native_args = (data, n or 0, k, seed, imbalance, trials,
                           vertex_weights)
            return "adjacency", native_args, return_result
        if kind == "sparse":
            eu, ev, ew_arr, n_sp = _sparse_to_arrays(graph, edge_weights)
            if n is None:
                n = n_sp
            native_args = (n, k, seed, imbalance, trials, eu, ev, ew_arr,
                           vertex_weights)
            return "arrays", native_args, return_result

    # Generic sequence: edge list vs adjacency list.
    kind, data, n_seq = _classify_sequence(graph, n)
    if n is None:
        n = n_seq
    if kind == "edge_list":
        if edge_weights is not None:
            eu, ev, ew_arr = _split_edge_rows(data, edge_weights)
            if n is None:
                n = int(max(max(eu), max(ev)) + 1)
            native_args = (n, k, seed, imbalance, trials, eu, ev, ew_arr,
                           vertex_weights)
            return "arrays", native_args, return_result
        native_args = (data, n or 0, k, seed, imbalance, trials,
                       vertex_weights)
        return "edge_list", native_args, return_result

    native_args = (data, n or 0, k, seed, imbalance, trials, vertex_weights)
    return "adjacency", native_args, return_result


def _split_edge_rows(rows: Sequence, edge_weights: Any):
    eu = [int(row[0]) for row in rows]
    ev = [int(row[1]) for row in rows]
    if _is_numpy(edge_weights):
        import numpy as np

        ew = np.ascontiguousarray(edge_weights)
    else:
        ew = [int(w) for w in edge_weights]
    return eu, ev, ew


def _csr_mapping_to_arrays(csr: dict, edge_weights: Any):
    indptr = csr.get("indptr", csr.get("offsets"))
    indices = csr.get("indices")
    data = csr.get("data", csr.get("weights"))
    n = len(indptr) - 1
    eu = []
    ev = []
    ew = []
    for u in range(n):
        for idx in range(int(indptr[u]), int(indptr[u + 1])):
            v = int(indices[idx])
            if u < v:  # symmetric CSR: emit each undirected edge once
                eu.append(u)
                ev.append(v)
                ew.append(int(data[idx]) if data is not None else 1)
    return eu, ev, ew, n


def _invoke(mode: str, native_args: tuple):
    native = _load_native()
    started = time.perf_counter()
    if mode == "arrays":
        labels, cut, part_weights = native.partition_arrays(*native_args)
    elif mode == "edge_list":
        labels, cut, part_weights = native.partition_edge_list(*native_args)
    elif mode == "adjacency":
        labels, cut, part_weights = native.partition_adjacency(*native_args)
    else:  # pragma: no cover
        raise RuntimeError(f"unknown native mode {mode!r}")
    elapsed = time.perf_counter() - started
    return labels, int(cut), [int(x) for x in part_weights], elapsed


def partition_graph(*args: Any, **kwargs: Any) -> PartitionLabels | PartitionResult:
    """Partition a weighted undirected graph into balanced K parts.

    Returns a :class:`PartitionLabels` list of length ``n`` (vertex id -> part
    id). The partition satisfies the documented 3% vertex-weight balance rule
    and minimises (heuristically, via the native multilevel/FM engine) the
    total weight of crossing edges.

    Calling conventions supported::

        partition_graph(edges, k)
        partition_graph(n, edges, k)
        partition_graph(adjacency, k=8, vertex_weights=vw, seed=1)
        partition_graph(n=n, k=8, eu=eu, ev=ev, ew=ew)
        partition_graph(graph, k, return_result=True)
    """
    mode, native_args, return_result = _resolve_plan(args, kwargs)
    n, k = native_args[0], native_args[1]
    seed = native_args[2]
    imbalance = native_args[3]
    vertex_weights = native_args[-1]

    labels, cut, part_weights, elapsed = _invoke(mode, native_args)

    total_weight = _sum_weights(vertex_weights, n)
    avg = total_weight / k if k > 0 else 0.0
    max_dev = 0.0
    if avg > 0:
        max_dev = max(abs(w - avg) / avg for w in part_weights)
    balanced = max_dev <= float(imbalance) + 1e-9

    result = PartitionLabels(
        labels,
        k=k,
        cut_weight=cut,
        part_weights=part_weights,
        max_deviation=max_dev,
        balanced=balanced,
        solve_seconds=elapsed,
        seed=seed,
    )
    if return_result:
        return PartitionResult(result)
    return result


# Convention aliases.
partition = partition_graph
balanced_partition = partition_graph
kway_partition = partition_graph
partition_balanced = partition_graph
fast_partition = partition_graph
graph_partition = partition_graph
solve_partition = partition_graph


def check_balance(labels: Sequence[int], vertex_weights: Any = None,
                  k: Optional[int] = None, tolerance: float = 0.03) -> bool:
    """Return True iff every part's vertex weight is within ``tolerance`` of
    the ideal ``total_weight / k`` (same rule as the task validator)."""
    n = len(labels)
    if k is None:
        k = int(max(labels) + 1) if n else 1
    weights = [1] * n
    if vertex_weights is not None:
        if _is_numpy(vertex_weights):
            weights = [int(x) for x in vertex_weights]
        else:
            weights = [int(x) for x in vertex_weights]
    part_weight = [0] * k
    for v, part in enumerate(labels):
        if 0 <= part < k:
            part_weight[part] += weights[v]
    total = sum(part_weight)
    if total <= 0:
        return True
    avg = total / k
    return all(abs(w - avg) / avg <= tolerance + 1e-12 for w in part_weight)


def cut_weight(graph: Any, labels: Sequence[int],
               edge_weights: Any = None) -> int:
    """Recompute the total cut weight of ``labels`` for a graph."""
    mode, native_args, _ = _resolve_plan((graph,), {"edge_weights": edge_weights})
    if mode == "edge_list":
        edges = native_args[0]
        total = 0
        for row in edges:
            u, v = int(row[0]), int(row[1])
            w = int(row[2]) if len(row) >= 3 else 1
            if labels[u] != labels[v]:
                total += w
        return total
    if mode == "adjacency":
        adj = native_args[0]
        total = 0
        for u, row in enumerate(adj):
            for entry in row:
                if isinstance(entry, (list, tuple)):
                    v, w = int(entry[0]), int(entry[1])
                else:
                    v, w = int(entry), 1
                if u < v and labels[u] != labels[v]:
                    total += w
        return total
    eu, ev, ew = native_args[5], native_args[6], native_args[7]
    total = 0
    for i in range(len(eu)):
        if labels[int(eu[i])] != labels[int(ev[i])]:
            total += int(ew[i]) if ew is not None else 1
    return total
