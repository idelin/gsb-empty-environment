"""Best-effort in-source build of the native extension."""

from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import sysconfig
import tempfile
from types import ModuleType


def _compiler() -> list[str]:
    configured = os.environ.get("CXX") or sysconfig.get_config_var("CXX")
    if not configured:
        configured = "c++"
    return shlex.split(str(configured))


def _extension_suffix() -> str:
    suffix = sysconfig.get_config_var("EXT_SUFFIX")
    if suffix:
        return str(suffix)
    if sys.platform == "darwin":
        return ".so"
    if sys.platform == "win32":
        return ".pyd"
    return ".so"


def _is_current(source: Path, target: Path) -> bool:
    try:
        return target.is_file() and target.stat().st_mtime >= source.stat().st_mtime
    except OSError:
        return False


def _load(path: Path) -> ModuleType:
    spec = importlib.util.spec_from_file_location("suffix_array._native", path)
    if spec is None or spec.loader is None:
        raise ImportError(f"Cannot load native suffix array extension at {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def build_native() -> ModuleType:
    package_dir = Path(__file__).resolve().parent
    source = package_dir / "native" / "token_suffix_array.cpp"
    if not source.is_file():
        raise ImportError(f"Native extension source is missing: {source}")

    suffix = _extension_suffix()
    installed = package_dir / f"_native{suffix}"
    if _is_current(source, installed):
        return _load(installed)

    include_paths = []
    paths = sysconfig.get_paths()
    for key in ("include", "platinclude"):
        value = paths.get(key)
        if value and value not in include_paths:
            include_paths.append(value)

    compiler = _compiler()
    compile_args = [
        *compiler,
        "-O3",
        "-std=c++17",
        "-DNDEBUG",
        "-fPIC",
    ]
    for include in include_paths:
        compile_args.extend(["-I", include])
    compile_args.extend(["-c", str(source), "-o", "native.o"])

    if sys.platform == "darwin":
        link_args = [*compiler, "native.o", "-bundle", "-undefined", "dynamic_lookup"]
    elif sys.platform == "win32":
        link_args = [*compiler, "native.o", "-shared"]
    else:
        link_args = [*compiler, "native.o", "-shared"]

    tmpdir = Path(
        tempfile.mkdtemp(
            prefix="token-suffix-array-",
            dir=os.environ.get("TMPDIR") or None,
        )
    )
    try:
        output_tmp = tmpdir / f"_native{suffix}"
        link_args.extend(["-o", str(output_tmp)])
        try:
            subprocess.run(
                compile_args,
                cwd=tmpdir,
                check=True,
                capture_output=True,
                text=True,
            )
            subprocess.run(
                link_args,
                cwd=tmpdir,
                check=True,
                capture_output=True,
                text=True,
            )
        except subprocess.CalledProcessError as error:
            details = (error.stdout or "") + (error.stderr or "")
            raise ImportError(
                "Failed to compile the native suffix array extension:\n"
                + details[-4000:]
            ) from error

        try:
            staged = package_dir / f"._native{suffix}.{os.getpid()}.tmp"
            shutil.copyfile(output_tmp, staged)
            os.replace(staged, installed)
            return _load(installed)
        except OSError:
            return _load(output_tmp)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


__all__ = ["build_native"]
