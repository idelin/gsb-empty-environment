"""Loader for the dependency-free C transport kernel.

The package ships the C source.  At import time the source is compiled into
the run's private TMPDIR (or returned from a content-addressed cache) with the
platform C compiler.  Nothing outside the Python standard library is needed
at run time.
"""

from __future__ import annotations

import ctypes
import hashlib
import os
import platform
import shlex
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

_HERE = Path(__file__).resolve().parent
_SOURCE = _HERE / "csinkhorn.c"
_LOCK = threading.Lock()
_LIB = None
_LOAD_ERROR = None


def _library_suffix() -> str:
    if sys.platform == "darwin":
        return ".dylib"
    if sys.platform.startswith("win"):
        return ".dll"
    return ".so"


def _cache_root() -> Path:
    base = os.environ.get("TMPDIR") or tempfile.gettempdir()
    return Path(base) / "entropyot-native"


def _compiler() -> str:
    return os.environ.get("CC") or os.environ.get("CXX") or "cc"


def _compile_command(source: Path, target: Path) -> list[str]:
    cc = shlex.split(_compiler())
    if sys.platform == "darwin":
        return cc + [
            "-O3",
            "-std=c11",
            "-fPIC",
            "-pthread",
            "-dynamiclib",
            "-o",
            str(target),
            str(source),
        ]
    if sys.platform.startswith("win"):
        return cc + [
            "-O3",
            "-std=c11",
            "-shared",
            "-o",
            str(target),
            str(source),
        ]
    return cc + [
        "-O3",
        "-std=c11",
        "-fPIC",
        "-pthread",
        "-shared",
        "-o",
        str(target),
        str(source),
        "-lm",
    ]


def _build(force: bool = False) -> Path:
    src_bytes = _SOURCE.read_bytes()
    digest = hashlib.sha256()
    digest.update(src_bytes)
    digest.update(platform.platform().encode())
    digest.update(platform.machine().encode())
    digest.update(_compiler().encode())
    tag = digest.hexdigest()[:20]
    suffix = _library_suffix()

    # Use an already built in-package library when possible, but never let a
    # stale binary shadow newer C source.
    bundled = _HERE / ("_entropy_ot_native" + suffix)
    if (not force) and bundled.exists() and bundled.stat().st_size > 0:
        return bundled

    root = _cache_root()
    root.mkdir(parents=True, exist_ok=True)
    target = root / ("libentropyot-" + tag + suffix)
    if (not force) and target.exists() and target.stat().st_size > 0:
        return target

    tmp = target.with_name(target.name + "." + str(os.getpid()) + ".tmp")
    try:
        proc = subprocess.run(
            _compile_command(_SOURCE, tmp),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
            timeout=90,
        )
        if proc.returncode != 0 or not tmp.exists():
            message = proc.stderr.decode("utf-8", "replace").strip()
            raise RuntimeError(
                "failed to compile native entropy-OT kernel: " + message
            )
        os.replace(tmp, target)
    finally:
        try:
            if tmp.exists():
                tmp.unlink()
        except OSError:
            pass
    return target


def load():
    """Return ``(ctypes.CDLL, None)`` or ``(None, reason)``."""
    global _LIB, _LOAD_ERROR
    if _LIB is not None or _LOAD_ERROR is not None:
        return _LIB, _LOAD_ERROR
    with _LOCK:
        if _LIB is not None or _LOAD_ERROR is not None:
            return _LIB, _LOAD_ERROR
        try:
            path = _build()
            try:
                lib = ctypes.CDLL(str(path))
            except OSError:
                path = _build(force=True)
                lib = ctypes.CDLL(str(path))
            _configure(lib)
            _LIB = lib
        except Exception as exc:  # pragma: no cover - platform dependent
            _LOAD_ERROR = str(exc)
        return _LIB, _LOAD_ERROR


def _configure(lib) -> None:
    c_int = ctypes.c_int
    c_long = ctypes.c_long
    dptr = ctypes.POINTER(ctypes.c_double)
    iptr = ctypes.POINTER(c_int)

    solve = lib.eot_solve_batch
    solve.restype = c_int
    solve.argtypes = [
        c_int, c_int, c_int,
        dptr, c_long, c_long, c_long,
        dptr, c_long, c_long,
        dptr, c_long, c_long,
        ctypes.c_double, c_int, ctypes.c_double, ctypes.c_double,
        c_int, ctypes.c_double,
        dptr, c_long, c_long, c_long,
        dptr, c_long, c_long,
        dptr, c_long, c_long,
        dptr, c_long, c_long,
        dptr, c_long, c_long,
        iptr, dptr, dptr,
        c_int,
    ]
    lib.eot_error_string.restype = ctypes.c_char_p
    lib.eot_error_string.argtypes = [c_int]


def available() -> bool:
    lib, _ = load()
    return lib is not None


def unavailable_reason() -> str | None:
    _, err = load()
    return err

