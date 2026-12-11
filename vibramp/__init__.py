"""High-performance sliding-window nearest-neighbour / matrix-profile module.

The public entry point :func:`matrix_profile` accepts a continuous floating
point time series and returns, for every sliding window position:

* the minimum z-normalised Euclidean distance to another window,
* the start index of that nearest neighbour,
* the start index of the globally most anomalous sub-segment.

A self-match exclusion neighbourhood and NaN/Inf gaps are handled exactly as a
double precision naive sliding-window reference. On first import the bundled C
kernel is compiled once with the platform C compiler and loaded through
``ctypes``; if no compiler is available a NumPy fallback with identical
semantics is used automatically.
"""

from __future__ import annotations

import ctypes
import hashlib
import os
import platform
import subprocess
import tempfile

import numpy as np

__all__ = [
    "matrix_profile",
    "locate_anomaly",
    "VibrampError",
]


class VibrampError(RuntimeError):
    """Raised for invalid arguments or a failed native build."""


_PACKAGE_DIR = os.path.dirname(os.path.abspath(__file__))
_SOURCE_PATH = os.path.join(_PACKAGE_DIR, "_vibramp_core.c")


def _candidate_compilers():
    cc = os.environ.get("CC")
    names = [cc] if cc else []
    names.extend(["cc", "clang", "gcc"])
    if platform.system() == "Windows":  # pragma: no cover - POSIX target host
        names.extend(["clang.exe", "gcc.exe", "cl.exe"])
    seen = set()
    for name in names:
        if name and name not in seen:
            seen.add(name)
            yield name


def _build_shared_library():
    """Compile the bundled C kernel once and return a loaded ctypes library."""
    with open(_SOURCE_PATH, "r", encoding="utf-8") as handle:
        source = handle.read()
    digest = hashlib.sha256(source.encode("utf-8")).hexdigest()[:16]
    ext = ".dylib" if platform.system() == "Darwin" else (
        ".dll" if platform.system() == "Windows" else ".so")
    cache_dir = os.path.join(tempfile.gettempdir(), "vibramp_cache")
    try:
        os.makedirs(cache_dir, exist_ok=True)
    except OSError:
        cache_dir = tempfile.gettempdir()
    lib_path = os.path.join(cache_dir, "vibramp_" + digest + ext)
    if os.path.exists(lib_path):
        return ctypes.CDLL(lib_path), lib_path

    is_windows = platform.system() == "Windows"
    last_error = None
    for compiler in _candidate_compilers():
        if is_windows and compiler.lower().endswith("cl.exe"):  # pragma: no cover
            cmd = [compiler, "/O2", "/LD", _SOURCE_PATH, "/Fe:" + lib_path]
        else:
            cmd = [
                compiler, "-O3", "-std=c11", "-fPIC",
                "-shared", _SOURCE_PATH, "-o", lib_path, "-lm",
            ]
        try:
            subprocess.run(
                cmd, check=True,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
        except (OSError, subprocess.CalledProcessError) as exc:
            last_error = exc
            continue
        return ctypes.CDLL(lib_path), lib_path
    raise VibrampError("native kernel build failed: %r" % (last_error,))


def _bind_kernel(lib):
    signature = [
        ctypes.POINTER(ctypes.c_double),  # x
        ctypes.c_int64,                  # n
        ctypes.c_int64,                  # m
        ctypes.c_int64,                  # exclusion radius
        ctypes.POINTER(ctypes.c_double),  # distance profile out
        ctypes.POINTER(ctypes.c_int64),   # neighbour index out
    ]
    for symbol in ("vrmp_matrix_profile", "vrmp_naive_profile"):
        fn = getattr(lib, symbol)
        fn.argtypes = signature
        fn.restype = ctypes.c_int
    return lib.vrmp_matrix_profile


try:
    _LIB, _LIB_PATH = _build_shared_library()
    _native_matrix_profile = _bind_kernel(_LIB)
    _BACKEND = "native"
except (OSError, VibrampError):  # pragma: no cover - exercised without cc
    _LIB = None
    _LIB_PATH = None
    _native_matrix_profile = None
    _BACKEND = "numpy"


def _as_contiguous_double(values):
    arr = np.asarray(values, dtype=np.float64)
    return np.ascontiguousarray(arr)


def _run_native(series, window, exclusion):
    n = int(series.shape[0])
    wcount = n - window + 1
    distances = np.empty(wcount, dtype=np.float64)
    neighbours = np.empty(wcount, dtype=np.int64)
    rc = _native_matrix_profile(
        series.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
        ctypes.c_int64(n),
        ctypes.c_int64(window),
        ctypes.c_int64(exclusion),
        distances.ctypes.data_as(ctypes.POINTER(ctypes.c_double)),
        neighbours.ctypes.data_as(ctypes.POINTER(ctypes.c_int64)),
    )
    if rc != 0:
        raise VibrampError("native kernel returned error code %d" % rc)
    return distances, neighbours


def _numpy_matrix_profile(series, window, exclusion):
    """NumPy fallback that mirrors the native numerical semantics."""
    n = series.shape[0]
    wcount = n - window + 1
    inv_m = 1.0 / window
    finite = np.isfinite(series)

    valid = np.zeros(wcount, dtype=bool)
    mean = np.zeros(wcount, dtype=np.float64)
    sstd = np.zeros(wcount, dtype=np.float64)
    for i in range(wcount):
        block = series[i:i + window]
        if not finite[i:i + window].all():
            continue
        mu = block.sum() * inv_m
        var = ((block - mu) ** 2).sum() * inv_m
        if not (var > 1e-12):
            continue
        valid[i] = True
        mean[i] = mu
        sstd[i] = np.sqrt(var)

    distances = np.full(wcount, np.inf, dtype=np.float64)
    neighbours = np.full(wcount, -1, dtype=np.int64)
    for i in range(wcount):
        if not valid[i]:
            continue
        best = np.inf
        best_j = -1
        left = series[i:i + window]
        for j in range(wcount):
            if not valid[j] or abs(i - j) <= exclusion:
                continue
            dot = float(np.dot(left, series[j:j + window]))
            corr = (dot - window * mean[i] * mean[j]) / (
                window * sstd[i] * sstd[j])
            corr = min(1.0, max(-1.0, corr))
            squared = max(0.0, 2.0 * window * (1.0 - corr))
            dist = np.sqrt(squared)
            if dist < best:
                best = dist
                best_j = j
        distances[i] = best
        neighbours[i] = best_j
    return distances, neighbours


def _resolve_exclusion(window, exclusion):
    if exclusion is None:
        return max(0, window // 2)
    exclusion = int(exclusion)
    if exclusion < 0:
        raise VibrampError("exclusion radius must be non-negative")
    return exclusion


def _validate(series, window):
    if series.ndim == 0 or series.size == 0:
        raise VibrampError("input time series must be non-empty")
    window = int(window)
    if window <= 0:
        raise VibrampError("window must be a positive integer")
    if window > series.shape[0]:
        raise VibrampError("window exceeds series length")
    return window


def matrix_profile(series, window, exclusion=None, return_all=False):
    """Compute the self-join matrix profile of a continuous time series.

    Parameters
    ----------
    series:
        1-D array-like of floats, or a 2-D ``(length, channels)`` array. In the
        multi-dimensional case each channel is processed independently and the
        returned distance profile is the element-wise maximum across channels
        (the most conservative anomaly score); per-channel results are exposed
        via ``return_all=True``.
    window:
        Sliding window length ``m`` (64-1024 typical, any positive int works).
    exclusion:
        Self-match exclusion radius. Candidate ``j`` is rejected when
        ``|i - j| <= exclusion``. Defaults to ``m // 2``.
    return_all:
        When true for 2-D input, also return the per-channel profiles.

    Returns
    -------
    dict with keys:
        ``distances``  : ``np.float64[n-m+1]`` minimum z-normalised distance
        ``neighbours`` : ``np.int64[n-m+1]``   nearest neighbour start index
        ``anomaly_index`` : int, argmax of the distance profile
    """
    raw = _as_contiguous_double(series)
    window = _validate(raw, window)
    exclusion = _resolve_exclusion(window, exclusion)

    if raw.ndim == 1:
        distances, neighbours = _dispatch(raw, window, exclusion)
        result = _package(distances, neighbours)
        return result

    if raw.ndim != 2:
        raise VibrampError("series must be 1-D or 2-D")

    channels = raw.shape[1]
    per_channel = []
    stacked_dist = []
    stacked_nn = []
    for channel in range(channels):
        dist, nn = _dispatch(raw[:, channel], window, exclusion)
        per_channel.append((dist, nn))
        stacked_dist.append(dist)
        stacked_nn.append(nn)
    distance_stack = np.vstack(stacked_dist)
    # Worst channel dominates the anomaly score. Invalid (inf) entries are
    # masked out so an all-inf column does not elect a bogus winner channel.
    finite_stack = np.isfinite(distance_stack)
    masked = np.where(finite_stack, distance_stack, -np.inf)
    aggregate_dist = masked.max(axis=0)
    no_candidate = ~np.isfinite(aggregate_dist)
    aggregate_dist[no_candidate] = np.inf
    winner_channel = np.argmax(masked, axis=0)
    aggregate_nn = np.choose(winner_channel, stacked_nn).astype(np.int64)
    aggregate_nn[no_candidate] = -1
    result = _package(aggregate_dist, aggregate_nn)
    if return_all:
        result["channels"] = per_channel
    return result


def _dispatch(series_1d, window, exclusion):
    if _native_matrix_profile is not None:
        return _run_native(series_1d, window, exclusion)
    return _numpy_matrix_profile(series_1d, window, exclusion)  # pragma: no cover


def _package(distances, neighbours):
    finite = np.isfinite(distances)
    if finite.any():
        anomaly_index = int(np.argmax(np.where(finite, distances, -np.inf)))
    else:
        anomaly_index = -1
    return {
        "distances": distances,
        "neighbours": neighbours,
        "anomaly_index": anomaly_index,
    }


def locate_anomaly(series, window, exclusion=None):
    """Convenience wrapper returning only the most anomalous window start."""
    return matrix_profile(series, window, exclusion)["anomaly_index"]


def backend():
    """Report the active compute backend (``"native"`` or ``"numpy"``)."""
    return _BACKEND


def shared_library_path():
    """Filesystem path of the compiled kernel, or ``None`` for the fallback."""
    return _LIB_PATH
