"""Build the mc_dtw C extension in-place when it is missing.

Scripts (``benchmark.py``, ``verify.py``) and ``conftest.py`` call
:func:`ensure_extension` before importing :mod:`mc_dtw`, so a fresh
workspace can be verified with just a Python interpreter and a C compiler.
The normal installation path remains ``pip install -e .`` or
``python setup.py build_ext --inplace``.
"""
from __future__ import annotations

import os
import subprocess
import sys
import sysconfig

ROOT = os.path.dirname(os.path.abspath(__file__))
PACKAGE_DIR = os.path.join(ROOT, "mc_dtw")


def extension_path() -> str | None:
    suffix = sysconfig.get_config_var("EXT_SUFFIX") or ".so"
    candidate = os.path.join(PACKAGE_DIR, "_native" + suffix)
    return candidate if os.path.exists(candidate) else None


def ensure_extension(verbose: bool = True) -> str:
    """Return the path to the built extension, building it if needed."""
    existing = extension_path()
    if existing is not None:
        return existing

    setup_py = os.path.join(ROOT, "setup.py")
    if not os.path.exists(setup_py):
        raise RuntimeError(f"setup.py not found at {setup_py}")

    if verbose:
        print("[bootstrap] building mc_dtw._native in-place ...", flush=True)
    completed = subprocess.run(
        [sys.executable, setup_py, "build_ext", "--inplace"],
        cwd=ROOT,
        check=False,
    )
    if completed.returncode != 0:
        raise RuntimeError(
            "C extension build failed; install Python development headers "
            "and a C compiler, or run: python setup.py build_ext --inplace"
        )
    built = extension_path()
    if built is None:
        raise RuntimeError(
            "build reported success but mc_dtw/_native extension was not found"
        )
    if verbose:
        print(f"[bootstrap] extension ready: {os.path.relpath(built, ROOT)}",
              flush=True)
    return built


if __name__ == "__main__":
    print(ensure_extension())
