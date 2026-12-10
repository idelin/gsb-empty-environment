"""Low-level ctypes binding to the native cosjoin C ABI.

The native library is a small C++17 shared object built from
``cosjoin/native/cosjoin.cpp``.  A prebuilt arm64 macOS library is shipped
under ``cosjoin/_lib``; if it cannot be loaded (different platform/arch),
:mod:`cosjoin._build` recompiles the bundled source with the system C++
compiler.
"""

from __future__ import annotations

import ctypes as _ct
import os
from pathlib import Path

import numpy as _np

CJ_DTYPE_INT32 = 0
CJ_DTYPE_INT64 = 1
CJ_DTYPE_FLOAT64 = 0
CJ_DTYPE_FLOAT32 = 1


class CjEdge(_ct.Structure):
    _fields_ = [
        ("i", _ct.c_int32),
        ("j", _ct.c_int32),
        ("score", _ct.c_double),
    ]


class CjResult(_ct.Structure):
    _fields_ = [
        ("edges", _ct.POINTER(CjEdge)),
        ("count", _ct.c_int64),
        ("candidates", _ct.c_int64),
        ("touches", _ct.c_int64),
        ("prefix_keys", _ct.c_int64),
        ("bound_rejected", _ct.c_int64),
        ("bound_survived", _ct.c_int64),
        ("n", _ct.c_int32),
        ("n_features", _ct.c_int32),
        ("threshold", _ct.c_double),
        ("build_seconds", _ct.c_double),
        ("join_seconds", _ct.c_double),
        ("total_seconds", _ct.c_double),
        ("error_code", _ct.c_int),
        ("error_message", _ct.c_char * 256),
    ]


_LIB: "_ct.CDLL | None" = None


def _candidate_lib_paths() -> list[Path]:
    pkg_dir = Path(__file__).resolve().parent
    lib_dir = pkg_dir / "_lib"
    names = ["libcosjoin.dylib", "libcosjoin.so", "cosjoin.dll", "libcosjoin.dll"]
    paths = [lib_dir / name for name in names]
    env_lib = os.environ.get("COSJOIN_LIB")
    if env_lib:
        paths.insert(0, Path(env_lib))
    return paths


def _load_library() -> _ct.CDLL:
    global _LIB
    if _LIB is not None:
        return _LIB

    last_error: Exception | None = None
    for path in _candidate_lib_paths():
        if not path.exists():
            continue
        try:
            lib = _ct.CDLL(str(path))
            _configure(lib)
            _LIB = lib
            return lib
        except OSError as exc:  # wrong arch / missing runtime etc.
            last_error = exc

    # No usable shipped library: compile the bundled source.
    from ._build import build_native_library

    built = Path(build_native_library())
    lib = _ct.CDLL(str(built))
    _configure(lib)
    _LIB = lib
    return lib


def _configure(lib: _ct.CDLL) -> None:
    lib.cj_run_csr.argtypes = [
        _ct.c_void_p, _ct.c_int,   # indptr, ptr dtype
        _ct.c_void_p, _ct.c_int,   # indices, idx dtype
        _ct.c_void_p, _ct.c_int,   # data, data dtype
        _ct.c_int64,               # n
        _ct.c_int64,               # n_features
        _ct.c_double,              # threshold
        _ct.POINTER(CjResult),     # out
    ]
    lib.cj_run_csr.restype = _ct.c_int
    lib.cj_free_result.argtypes = [_ct.POINTER(CjResult)]
    lib.cj_free_result.restype = None
    lib.cj_version.argtypes = []
    lib.cj_version.restype = _ct.c_char_p


def library_version() -> str:
    return _load_library().cj_version().decode("utf-8", "replace")


def free_result(result: CjResult) -> None:
    lib = _load_library()
    lib.cj_free_result(_ct.byref(result))


def extract_edges(result: CjResult) -> tuple[_np.ndarray, _np.ndarray, _np.ndarray]:
    """Copy the native edge array into compact numpy arrays (i, j, score)."""
    count = int(result.count)
    edge_dtype = _np.dtype([("i", "<i4"), ("j", "<i4"), ("score", "<f8")])
    packed = _np.empty(count, dtype=edge_dtype)
    if count > 0:
        addr = _ct.cast(result.edges, _ct.c_void_p).value
        _ct.memmove(packed.ctypes.data, addr, count * _ct.sizeof(CjEdge))
    ii = packed["i"].astype(_np.int64, copy=True)
    jj = packed["j"].astype(_np.int64, copy=True)
    ss = packed["score"].astype(_np.float64, copy=True)
    return ii, jj, ss


def run_csr(indptr: _np.ndarray, indices: _np.ndarray, data: _np.ndarray,
            n: int, n_features: int, threshold: float) -> CjResult:
    """Invoke the engine on canonical CSR arrays.

    Arrays must be contiguous; the caller keeps them alive for the duration
    of the synchronous call.
    """
    lib = _load_library()

    indptr = _np.ascontiguousarray(indptr)
    indices = _np.ascontiguousarray(indices)
    data = _np.ascontiguousarray(data)

    if indptr.dtype == _np.int32:
        ptr_code = CJ_DTYPE_INT32
    elif indptr.dtype == _np.int64:
        ptr_code = CJ_DTYPE_INT64
    else:
        raise TypeError(f"indptr dtype must be int32/int64, got {indptr.dtype}")

    if indices.dtype == _np.int32:
        idx_code = CJ_DTYPE_INT32
    elif indices.dtype == _np.int64:
        idx_code = CJ_DTYPE_INT64
    else:
        raise TypeError(f"indices dtype must be int32/int64, got {indices.dtype}")

    if data.dtype == _np.float64:
        data_code = CJ_DTYPE_FLOAT64
    elif data.dtype == _np.float32:
        data_code = CJ_DTYPE_FLOAT32
    else:
        raise TypeError(f"data dtype must be float32/float64, got {data.dtype}")

    result = CjResult()
    rc = lib.cj_run_csr(
        indptr.ctypes.data_as(_ct.c_void_p), ptr_code,
        indices.ctypes.data_as(_ct.c_void_p), idx_code,
        data.ctypes.data_as(_ct.c_void_p), data_code,
        _ct.c_int64(int(n)),
        _ct.c_int64(int(n_features)),
        _ct.c_double(float(threshold)),
        _ct.byref(result),
    )
    if rc != 0 or result.error_code != 0:
        message = result.error_message.decode("utf-8", "replace").strip()
        free_result(result)
        raise RuntimeError(
            f"cosjoin native engine failed (return code {rc}): {message or 'unknown error'}"
        )
    return result
