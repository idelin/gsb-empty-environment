"""ctypes binding to the compiled C++ replay core.

The binding uses the stable ``extern "C"`` ABI in
``hftbook/native/hft_abi.cpp``.  The hot path makes exactly one native call
per replay; event arrays are passed by pointer/stride with no per-event
Python marshaling.
"""

from __future__ import annotations

import array as _array
import ctypes
import os
import sys
from pathlib import Path
from typing import Any, Optional

from .schema import N_FEATURES

PKG_DIR = Path(__file__).resolve().parent
_LIB_SUFFIX = ".dylib" if sys.platform == "darwin" else ".so"
_DEFAULT_LIB = PKG_DIR / f"libhftbook{_LIB_SUFFIX}"

_ARRAY_CTYPE = {
    "B": ctypes.c_uint8,
    "b": ctypes.c_int8,
    "H": ctypes.c_uint16,
    "h": ctypes.c_int16,
    "I": ctypes.c_uint32,
    "i": ctypes.c_int32,
    "Q": ctypes.c_uint64,
    "q": ctypes.c_int64,
    "d": ctypes.c_double,
}

_lib: Optional[ctypes.CDLL] = None


def _configure(lib: ctypes.CDLL) -> None:
    pointer_args = [ctypes.c_void_p] * 5
    lib.hft_replay_narrow_c.argtypes = [
        *pointer_args,
        ctypes.c_int64,   # n
        ctypes.c_void_p,  # sample indices
        ctypes.c_int64,   # nsamp
        ctypes.c_void_p,  # output matrix
        ctypes.c_int64,   # output row stride in doubles
        ctypes.c_double,  # tick scale
        ctypes.c_int32,   # flags
    ]
    lib.hft_replay_narrow_c.restype = ctypes.c_int
    lib.hft_ncols.argtypes = []
    lib.hft_ncols.restype = ctypes.c_int

    # Strided variants (used for non-canonical / structured views).
    for name, price_ct in (
        ("hft_replay_narrow", ctypes.c_int32),
        ("hft_replay_ticks64", ctypes.c_int64),
        ("hft_replay_f64", ctypes.c_double),
    ):
        if hasattr(lib, name):
            fn = getattr(lib, name)
            fn.argtypes = [
                ctypes.c_void_p, ctypes.c_int64,  # codes
                ctypes.c_void_p, ctypes.c_int64,  # oids
                ctypes.c_void_p, ctypes.c_int64,  # prices
                ctypes.c_void_p, ctypes.c_int64,  # qtys
                ctypes.c_void_p, ctypes.c_int64,  # qty2
                ctypes.c_int64,                   # n
                ctypes.c_void_p, ctypes.c_int64,  # samples
                ctypes.c_int64,                   # nsamp
                ctypes.c_void_p,                   # out
                ctypes.c_int64,                   # out stride
            ] + ([ctypes.c_double] if name != "hft_replay_f64" else []) + [
                ctypes.c_int32
            ]
            fn.restype = ctypes.c_int


def load_library() -> ctypes.CDLL:
    """Load (and if needed build) the native shared library."""
    global _lib
    if _lib is not None:
        return _lib

    candidates = []
    env_path = os.environ.get("HFTBOOK_LIB")
    if env_path:
        candidates.append(Path(env_path))
    candidates.append(_DEFAULT_LIB)

    last_error: Optional[BaseException] = None
    for path in candidates:
        if not path.exists():
            continue
        try:
            lib = ctypes.CDLL(str(path))
            _configure(lib)
            _lib = lib
            return lib
        except OSError as exc:  # wrong arch / corrupted library
            last_error = exc

    from .build_native import build_library

    built = build_library()
    lib = ctypes.CDLL(str(built))
    _configure(lib)
    _lib = lib
    return lib


def buffer_pointer(buffer: Any) -> tuple[int, int, list[Any]]:
    """Return ``(data_pointer, element_stride_bytes, keepalive)``."""
    keepalive: list[Any] = []
    if hasattr(buffer, "ctypes"):  # numpy ndarray
        import numpy as np

        arr = buffer
        if not arr.flags["C_CONTIGUOUS"]:
            arr = np.ascontiguousarray(arr)
        keepalive.append(arr)
        return int(arr.ctypes.data), int(arr.strides[0]), keepalive
    if isinstance(buffer, _array.array):
        ctype = _ARRAY_CTYPE[buffer.typecode]
        carr = (ctype * len(buffer)).from_buffer(buffer)
        keepalive.extend([carr, buffer])
        return ctypes.addressof(carr), ctypes.sizeof(ctype), keepalive
    if isinstance(buffer, ctypes.Array):
        keepalive.append(buffer)
        return ctypes.addressof(buffer), ctypes.sizeof(buffer._type_), keepalive
    raise TypeError(f"unsupported column buffer type: {type(buffer)!r}")


def replay_native(ci: Any, samples: Any) -> tuple[ctypes.Array, int]:
    """Run the native core for a :class:`~hftbook.events.CanonicalInput`.

    ``samples`` must be a contiguous int64 sequence sorted ascending.
    Returns the flat ``c_double`` output buffer and the sample count.
    """
    lib = load_library()
    n = len(ci.codes)
    nsamp = len(samples)
    if nsamp == 0:
        return (ctypes.c_double * 0)(), 0

    out = (ctypes.c_double * (nsamp * N_FEATURES))()

    keep: list[Any] = [out]
    p_code, s_code, k = buffer_pointer(ci.codes); keep.extend(k)
    p_oid, s_oid, k = buffer_pointer(ci.oids); keep.extend(k)
    p_px, s_px, k = buffer_pointer(ci.prices); keep.extend(k)
    p_q, s_q, k = buffer_pointer(ci.qtys); keep.extend(k)
    p_q2, s_q2, k = buffer_pointer(ci.qty2); keep.extend(k)
    p_samp, s_samp, k = buffer_pointer(samples); keep.extend(k)

    if ci.variant == "narrow":
        rc = lib.hft_replay_narrow_c(
            p_code, p_oid, p_px, p_q, p_q2,
            ctypes.c_int64(n), p_samp, ctypes.c_int64(nsamp),
            ctypes.addressof(out), ctypes.c_int64(N_FEATURES),
            ctypes.c_double(ci.price_scale), ctypes.c_int32(ci.flags),
        )
    elif ci.variant == "ticks64":
        rc = lib.hft_replay_ticks64(
            p_code, s_code, p_oid, s_oid, p_px, s_px, p_q, s_q, p_q2, s_q2,
            ctypes.c_int64(n), p_samp, s_samp, ctypes.c_int64(nsamp),
            ctypes.addressof(out), ctypes.c_int64(N_FEATURES),
            ctypes.c_double(ci.price_scale), ctypes.c_int32(ci.flags),
        )
    else:  # f64 raw prices
        rc = lib.hft_replay_f64(
            p_code, s_code, p_oid, s_oid, p_px, s_px, p_q, s_q, p_q2, s_q2,
            ctypes.c_int64(n), p_samp, s_samp, ctypes.c_int64(nsamp),
            ctypes.addressof(out), ctypes.c_int64(N_FEATURES),
            ctypes.c_int32(ci.flags),
        )

    if rc != 0:
        raise RuntimeError(
            f"native replay failed with code {rc} "
            "(-1 bad arguments, -2 invalid sample indices, -3 non-finite price, "
            "-99 internal exception)"
        )
    return out, nsamp
