from __future__ import annotations

import importlib
import os
import pathlib
import subprocess
import sysconfig


def _compiler() -> str:
    candidates = [
        os.environ.get("CXX"),
        os.environ.get("CC"),
        sysconfig.get_config_var("CXX"),
        sysconfig.get_config_var("CC"),
    ]
    for candidate in candidates:
        if candidate:
            name = candidate.split()[0]
            if pathlib.Path(name).exists():
                return name
    return "clang"


def _source() -> pathlib.Path:
    here = pathlib.Path(__file__).resolve().parent
    local = here / "_sparse_matching.c"
    if local.exists():
        return local
    root = here.parent / "csrc" / "sparse_matching.c"
    if root.exists():
        return root
    raise RuntimeError("compiled extension is missing and C source is unavailable")


def ensure_extension():
    try:
        return importlib.import_module(f"{__package__}._sparse_matching")
    except ImportError:
        pass
    here = pathlib.Path(__file__).resolve().parent
    suffix = sysconfig.get_config_var("EXT_SUFFIX") or ".so"
    target = here / f"_sparse_matching{suffix}"
    include = sysconfig.get_paths()["include"]
    cmd = [
        _compiler(),
        "-O3",
        "-std=c11",
        "-fPIC",
        "-shared",
    ]
    if sysconfig.get_platform().startswith("macosx"):
        cmd.append("-undefined")
        cmd.append("dynamic_lookup")
    sdk = os.environ.get("SDKROOT")
    if sdk and pathlib.Path(sdk).exists():
        cmd.extend(["-isysroot", sdk])
    cmd.extend([f"-I{include}", str(_source()), "-o", str(target)])
    subprocess.check_call(cmd)
    if sysconfig.get_platform().startswith("macosx"):
        try:
            subprocess.run(
                ["codesign", "--force", "--sign", "-", str(target)],
                check=False,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
        except OSError:
            pass
    importlib.invalidate_caches()
    return importlib.import_module(f"{__package__}._sparse_matching")
