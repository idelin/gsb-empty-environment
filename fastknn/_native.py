"""ctypes binding and on-demand build for the fastknn native engine."""

from __future__ import annotations

import ctypes
import os
import platform
import subprocess
import sys
import threading

_HERE = os.path.dirname(os.path.abspath(__file__))
_WORKSPACE = os.path.dirname(_HERE)
_SOURCE_CANDIDATES = [
    os.path.join(_HERE, "knn_engine.c"),
    os.path.join(_WORKSPACE, "native", "knn_engine.c"),
    os.path.join(_WORKSPACE, "knn_engine.c"),
]
_LIB_NAMES = [
    "_libfastknn.dylib",
    "libfastknn.dylib",
    "_libfastknn.so",
    "libfastknn.so",
    "fastknn_native.dylib",
]
_SEARCH_DIRS = [
    _HERE,
    os.path.join(_WORKSPACE, "native", "build"),
    os.path.join(_WORKSPACE, "build"),
    os.path.join(_WORKSPACE, "native"),
]

_lib: ctypes.CDLL | None = None
_load_lock = threading.Lock()
_load_error: str | None = None


class NativeLoadError(RuntimeError):
    pass


def _find_existing_lib() -> str | None:
    for directory in _SEARCH_DIRS:
        for name in _LIB_NAMES:
            path = os.path.join(directory, name)
            if os.path.isfile(path):
                return path
    return None


def _find_source() -> str | None:
    for path in _SOURCE_CANDIDATES:
        if os.path.isfile(path):
            return path
    return None


def _compile_lib(source: str) -> str | None:
    """Compile the C engine into the package directory with the host compiler."""
    cc = os.environ.get("CC") or os.environ.get("CXX") or "clang"
    if cc.endswith("c++") or cc.endswith("g++"):
        cc = cc[:-3] + "cc" if cc.endswith("c++") else cc
    out_path = os.path.join(_HERE, "_libfastknn.dylib")
    if sys.platform.startswith("linux"):
        out_path = os.path.join(_HERE, "_libfastknn.so")
    cmd = [cc, "-O3", "-std=c11", "-fPIC", "-Wall", "-Wno-deprecated-declarations"]
    if sys.platform == "darwin":
        cmd += ["-dynamiclib", "-framework", "Accelerate"]
    else:
        cmd += ["-shared"]
    cmd += [source, "-o", out_path]
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    except (OSError, subprocess.SubprocessError):
        return None
    if proc.returncode != 0 or not os.path.isfile(out_path):
        return None
    return out_path


def load_native() -> ctypes.CDLL:
    global _lib, _load_error
    if _lib is not None:
        return _lib
    with _load_lock:
        if _lib is not None:
            return _lib
        path = _find_existing_lib()
        if path is None:
            source = _find_source()
            if source is not None:
                path = _compile_lib(source)
        if path is None:
            raise NativeLoadError(
                "fastknn native library not found and automatic compilation failed; "
                "run `bash build_native.sh` or install the package build. "
                f"last_error={_load_error!r}"
            )
        try:
            lib = ctypes.CDLL(path)
        except OSError as exc:  # pragma: no cover - environment dependent
            _load_error = str(exc)
            raise NativeLoadError(f"cannot load native library {path}: {exc}") from exc

        lib.knn_batch_search_f32.argtypes = [
            ctypes.c_void_p,  # base
            ctypes.c_int,     # n
            ctypes.c_int,     # d
            ctypes.c_void_p,  # query
            ctypes.c_int,     # m
            ctypes.c_int,     # k
            ctypes.c_int,     # metric
            ctypes.c_void_p,  # out_idx int64
            ctypes.c_void_p,  # out_val float32 (nullable)
        ]
        lib.knn_batch_search_f32.restype = ctypes.c_int
        if hasattr(lib, "knn_version_string"):
            lib.knn_version_string.argtypes = []
            lib.knn_version_string.restype = ctypes.c_char_p
        if hasattr(lib, "knn_has_neon"):
            lib.knn_has_neon.argtypes = []
            lib.knn_has_neon.restype = ctypes.c_int
        _lib = lib
        return _lib


def native_available() -> bool:
    try:
        load_native()
        return True
    except NativeLoadError:
        return False


def version_string() -> str:
    try:
        lib = load_native()
        if hasattr(lib, "knn_version_string"):
            return lib.knn_version_string().decode("utf-8", "replace")
    except NativeLoadError:
        pass
    return "fastknn-python-fallback"


def platform_info() -> dict:
    return {
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python": sys.version.split()[0],
        "lib_path": _find_existing_lib(),
        "native_available": native_available(),
        "version": version_string(),
    }


def native_search(base_ptr: int, n: int, d: int, query_ptr: int, m: int,
                  k: int, metric: int, idx_ptr: int, val_ptr: int | None) -> int:
    lib = load_native()
    return lib.knn_batch_search_f32(
        base_ptr, n, d, query_ptr, m, k, metric, idx_ptr, val_ptr,
    )
