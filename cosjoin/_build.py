"""Build the native shared library from the bundled C++ source."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def _source_path() -> Path:
    return Path(__file__).resolve().parent / "native" / "cosjoin.cpp"


def _output_name() -> str:
    if sys.platform == "darwin":
        return "libcosjoin.dylib"
    if sys.platform.startswith("win"):
        return "cosjoin.dll"
    return "libcosjoin.so"


def _compiler() -> list[str]:
    env_cxx = os.environ.get("CXX") or os.environ.get("CC")
    if env_cxx:
        return [env_cxx]
    for candidate in ("clang++", "clang", "c++", "g++"):
        found = shutil.which(candidate)
        if found:
            return [found]
    # Common macOS Command Line Tools location even without PATH setup.
    clt = Path("/Library/Developer/CommandLineTools/usr/bin/clang++")
    if clt.exists():
        return [str(clt)]
    raise RuntimeError(
        "No C++ compiler found; install clang/g++ or set CXX to a C++ compiler."
    )


def build_native_library() -> str:
    """Compile the engine and return the path to the produced library."""
    source = _source_path()
    if not source.exists():
        raise FileNotFoundError(f"Native source not found: {source}")

    name = _output_name()
    package_lib_dir = Path(__file__).resolve().parent / "_lib"
    try:
        package_lib_dir.mkdir(parents=True, exist_ok=True)
        out_path = package_lib_dir / name
        probe = package_lib_dir / ".write_probe"
        probe.write_bytes(b"ok")
        probe.unlink()
    except OSError:
        cache_root = Path(os.environ.get("TMPDIR") or tempfile.gettempdir())
        out_dir = cache_root / "cosjoin-native-build"
        out_dir.mkdir(parents=True, exist_ok=True)
        out_path = out_dir / name

    cmd = _compiler() + [
        "-O3",
        "-std=c++17",
        "-fPIC",
        "-Wall",
        "-shared",
        str(source),
        "-o",
        str(out_path),
    ]
    if sys.platform == "darwin":
        cmd += ["-arch", "arm64"] if _is_arm64() else ["-arch", "x86_64"]

    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(
            "Failed to build cosjoin native library:\n"
            + " ".join(cmd)
            + "\n"
            + proc.stderr[-4000:]
        )
    return str(out_path)


def _is_arm64() -> bool:
    try:
        import platform

        return platform.machine() in ("arm64", "aarch64")
    except Exception:
        return True


if __name__ == "__main__":
    print(build_native_library())
