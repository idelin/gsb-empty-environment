"""ctypes binding for the compact C++ mining core."""

from __future__ import annotations

import ctypes
import os
import platform
import shutil
import subprocess
import sys
from pathlib import Path

PACKAGE_DIR = Path(__file__).resolve().parent
SOURCE_PATH = PACKAGE_DIR.parent / "native" / "seqclosed_core.cpp"


class NativeUnavailable(RuntimeError):
    """Raised when the native core cannot be loaded or built."""


class Request(ctypes.Structure):
    _fields_ = [
        ("events", ctypes.POINTER(ctypes.c_uint32)),
        ("offsets", ctypes.POINTER(ctypes.c_uint64)),
        ("sequence_count", ctypes.c_uint64),
        ("min_support", ctypes.c_uint64),
        ("max_length", ctypes.c_int64),
        ("max_gap", ctypes.c_uint64),
        ("gap_enabled", ctypes.c_int),
        ("gap_distance_mode", ctypes.c_int),
    ]


class OutputPattern(ctypes.Structure):
    _fields_ = [
        ("pattern_length", ctypes.c_uint64),
        ("pattern", ctypes.POINTER(ctypes.c_uint32)),
        ("support", ctypes.c_uint64),
        ("first_position_sum", ctypes.c_uint64),
        ("first_position_mean", ctypes.c_double),
    ]


class OutputResult(ctypes.Structure):
    _fields_ = [
        ("patterns", ctypes.POINTER(OutputPattern)),
        ("count", ctypes.c_uint64),
    ]


def library_candidates() -> list[Path]:
    system = platform.system().lower()
    machine = platform.machine().lower()
    names: list[str] = []
    if system == "darwin":
        names = ["libseqclosed_core.dylib", "seqclosed_core.dylib"]
    elif system == "windows":
        names = ["seqclosed_core.dll", "libseqclosed_core.dll"]
    else:
        names = ["libseqclosed_core.so", "seqclosed_core.so"]

    candidates = [PACKAGE_DIR / name for name in names]
    candidates.append(PACKAGE_DIR.parent / "native" / names[0])
    candidates.append(PACKAGE_DIR.parent / "native" / "build" / names[0])
    candidates.append(PACKAGE_DIR / "native" / names[0])
    return candidates


def build_library() -> Path:
    """Build the C++ shared library next to this Python package."""
    if not SOURCE_PATH.exists():
        raise NativeUnavailable(f"native source is missing: {SOURCE_PATH}")

    output = PACKAGE_DIR / (
        "libseqclosed_core.dylib"
        if platform.system() == "Darwin"
        else "seqclosed_core.dll"
        if platform.system() == "Windows"
        else "libseqclosed_core.so"
    )

    compiler = os.environ.get("CXX") or os.environ.get("CC")
    if compiler and Path(compiler).is_file():
        compile_command = [compiler]
    else:
        compiler = shutil.which("clang++") or shutil.which("c++") or shutil.which("g++")
        if compiler is None:
            raise NativeUnavailable("no C++ compiler found for seqclosed native core")
        compile_command = [compiler]

    compile_command.extend(
        [
            "-std=c++17",
            "-O3",
            "-fvisibility=hidden",
        ]
    )
    if platform.system() == "Darwin":
        compile_command.append("-dynamiclib")
    elif platform.system() != "Windows":
        compile_command.extend(["-shared", "-fPIC"])

    compile_command.extend([str(SOURCE_PATH), "-o", str(output)])

    try:
        subprocess.run(
            compile_command,
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=120,
        )
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
        detail = getattr(exc, "stderr", "") or str(exc)
        raise NativeUnavailable(f"failed to build seqclosed core: {detail}") from exc

    return output


_library: ctypes.CDLL | None = None


def _configure_library(library: ctypes.CDLL) -> None:
    library.seqclosed_mine_u32.argtypes = [
        ctypes.POINTER(Request),
        ctypes.POINTER(OutputResult),
    ]
    library.seqclosed_mine_u32.restype = ctypes.c_int
    library.seqclosed_free_result.argtypes = [ctypes.POINTER(OutputResult)]
    library.seqclosed_free_result.restype = None
    library.seqclosed_last_error.argtypes = []
    library.seqclosed_last_error.restype = ctypes.c_char_p


def load_library() -> ctypes.CDLL:
    global _library
    if _library is not None:
        return _library

    last_error: Exception | None = None
    for candidate in library_candidates():
        if not candidate.exists():
            continue
        try:
            library = ctypes.CDLL(str(candidate), mode=ctypes.RTLD_LOCAL)
            _configure_library(library)
            _library = library
            return library
        except (OSError, AttributeError) as exc:
            last_error = exc

    try:
        built = build_library()
        library = ctypes.CDLL(str(built), mode=ctypes.RTLD_LOCAL)
        _configure_library(library)
        _library = library
        return library
    except NativeUnavailable as exc:
        if last_error is not None:
            raise NativeUnavailable(
                f"could not load seqclosed library: {last_error}; {exc}"
            ) from exc
        raise


def mine_u32(
    events: "ctypes.Array[ctypes.c_uint32]",
    offsets: "ctypes.Array[ctypes.c_uint64]",
    sequence_count: int,
    min_support: int,
    max_length: int,
    max_gap: int | None,
    gap_distance_mode: bool,
) -> list[dict]:
    library = load_library()
    request = Request()
    event_address = events.buffer_info()[0]
    offset_address = offsets.buffer_info()[0]
    request.events = ctypes.cast(
        event_address, ctypes.POINTER(ctypes.c_uint32)
    )
    request.offsets = ctypes.cast(
        offset_address, ctypes.POINTER(ctypes.c_uint64)
    )
    request.sequence_count = sequence_count
    request.min_support = min_support
    request.max_length = -1 if max_length is None else max_length
    request.max_gap = 0 if max_gap is None else max_gap
    request.gap_enabled = 0 if max_gap is None else 1
    request.gap_distance_mode = 1 if gap_distance_mode else 0

    result = OutputResult()
    return_code = library.seqclosed_mine_u32(
        ctypes.byref(request), ctypes.byref(result)
    )
    if return_code != 0:
        message = library.seqclosed_last_error()
        text = message.decode("utf-8", "replace") if message else "unknown native error"
        raise RuntimeError(text)

    records: list[dict] = []
    try:
        for index in range(result.count):
            source = result.patterns[index]
            pattern = [
                source.pattern[position]
                for position in range(source.pattern_length)
            ]
            records.append(
                {
                    "pattern": pattern,
                    "support": int(source.support),
                    "first_position_sum": int(source.first_position_sum),
                    "first_position_mean": float(source.first_position_mean),
                }
            )
    finally:
        library.seqclosed_free_result(ctypes.byref(result))

    return records
