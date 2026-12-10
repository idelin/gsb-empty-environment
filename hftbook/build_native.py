"""Compile the C++17 replay core into a shared library on demand.

The package ships a prebuilt ``libhftbook.dylib``/``.so`` for the reference
platform, but :func:`hftbook.native.load_library` calls this builder when the
shipped library is missing or has the wrong architecture.  Only a C++17
compiler is required (no Python headers, no third-party dependencies).
"""

from __future__ import annotations

import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PKG_DIR = Path(__file__).resolve().parent
NATIVE_DIR = PKG_DIR / "native"
ABI_SOURCE = NATIVE_DIR / "hft_abi.cpp"
CORE_HEADER = NATIVE_DIR / "hft_core.hpp"


def library_name() -> str:
    if sys.platform == "darwin":
        return "libhftbook.dylib"
    return "libhftbook.so"


def find_compiler() -> str:
    candidates = []
    env_cxx = os.environ.get("CXX") or os.environ.get("CXX_FOR_BUILD")
    if env_cxx:
        candidates.append(env_cxx)
    for name in ("clang++", "g++", "c++"):
        found = shutil.which(name)
        if found:
            candidates.append(found)
    candidates.extend(
        [
            "/Library/Developer/CommandLineTools/usr/bin/clang++",
            "/usr/bin/clang++",
            "/usr/bin/g++",
            "/opt/homebrew/bin/clang++",
            "/opt/homebrew/bin/g++",
        ]
    )
    for candidate in candidates:
        if candidate and Path(candidate).exists():
            return candidate
    raise RuntimeError(
        "No C++ compiler found. Install Clang/GCC (e.g. Xcode Command Line "
        "Tools) or set the CXX environment variable."
    )


def _writable(path: Path) -> bool:
    try:
        path.mkdir(parents=True, exist_ok=True)
        probe = path / ".write_probe"
        probe.write_bytes(b"x")
        probe.unlink()
        return True
    except OSError:
        return False


def build_library(verbose: bool = False) -> Path:
    """Compile the core and return the path to the shared library."""
    if not ABI_SOURCE.exists():
        raise FileNotFoundError(f"missing native source: {ABI_SOURCE}")

    name = library_name()
    package_lib = PKG_DIR / name

    # Prefer building next to the package (source-tree / editable installs).
    if _writable(PKG_DIR):
        output = package_lib
    else:
        cache_dir = Path(
            os.environ.get("HFTBOOK_CACHE_DIR")
            or (Path(tempfile.gettempdir()) / "hftbook-native")
        )
        cache_dir.mkdir(parents=True, exist_ok=True)
        output = cache_dir / name

    compiler = find_compiler()
    cmd = [
        compiler,
        "-O3",
        "-std=c++17",
        "-fPIC",
        "-fvisibility=hidden",
        "-DNDEBUG",
    ]
    if sys.platform == "darwin":
        cmd += ["-shared", f"-arch={platform.machine()}"]
    else:
        cmd += ["-shared"]
    cmd += [str(ABI_SOURCE), "-o", str(output)]

    if verbose:
        print("+", " ".join(cmd))
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(
            f"native build failed ({compiler}) rc={proc.returncode}\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return output


def main() -> int:
    path = build_library(verbose=True)
    print(f"built {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
