from __future__ import annotations

import base64
import csv
import hashlib
import io
import os
import pathlib
import shutil
import subprocess
import sys
import sysconfig
import tempfile
import zipfile


ROOT = pathlib.Path(__file__).resolve().parent
PKG = "sparse_bipartite"
EXT_SOURCES = [
    ROOT / "csrc" / "sparse_matching.c",
]


def _metadata() -> str:
    return (
        "Metadata-Version: 2.1\n"
        "Name: w09-700df61318\n"
        "Version: 0.1.0\n"
        "Summary: Exact incremental sparse bipartite min-cost matching\n"
    )


def _wheel_name() -> str:
    tag = sysconfig.get_config_var("SOABI") or "cp312-cp312-macosx_11_0_arm64"
    return f"w09_700df61318-0.1.0-{tag}-{sysconfig.get_platform().replace('-', '_')}.whl"


def _compile_extension(out_dir: pathlib.Path) -> pathlib.Path:
    include = sysconfig.get_paths()["include"]
    ext_suffix = sysconfig.get_config_var("EXT_SUFFIX") or ".so"
    out = out_dir / f"_sparse_matching{ext_suffix}"
    compiler = os.environ.get("CXX") or os.environ.get("CC") or sysconfig.get_config_var("CC") or "clang"
    compiler = compiler.split()[0]
    cmd = [
        compiler,
        "-O3",
        "-std=c11",
        "-fPIC",
        "-shared",
        f"-I{include}",
    ]
    sdk = os.environ.get("SDKROOT")
    if sdk and pathlib.Path(sdk).exists():
        cmd.extend(["-isysroot", sdk])
    cmd.extend(str(p) for p in EXT_SOURCES)
    cmd.extend(["-o", str(out)])
    subprocess.check_call(cmd)
    return out


def _wheel_contents(wheel_bytes: io.BytesIO) -> None:
    pass


def _utils():
    return (
        "Wheel-Version: 1.0\n"
        "Generator: local-build-backend\n"
        "Root-Is-Purelib: false\n"
        "Tag: py3-none-any\n"
    )


def _record_hash(data: bytes) -> str:
    digest = hashlib.sha256(data).digest()
    return "sha256=" + base64.urlsafe_b64encode(digest).rstrip(b"=").decode()


def _write_wheel(wheel_path: pathlib.Path) -> None:
    dist_info = "w09_700df61318-0.1.0.dist-info"
    records: list[tuple[str, str, str]] = []
    with tempfile.TemporaryDirectory() as tmp:
        ext = _compile_extension(pathlib.Path(tmp))
        with zipfile.ZipFile(wheel_path, "w", zipfile.ZIP_DEFLATED) as zf:
            for name in ("__init__.py", "_core.py", "reference.py", "errors.py"):
                src = ROOT / PKG / name
                arc = f"{PKG}/{name}"
                data = src.read_bytes()
                zf.writestr(arc, data)
                records.append((arc, _record_hash(data), str(len(data))))
            arc = f"{PKG}/{ext.name}"
            data = ext.read_bytes()
            zf.writestr(arc, data)
            records.append((arc, _record_hash(data), str(len(data))))
            for arc, data in (
                (f"{dist_info}/METADATA", _metadata().encode()),
                (f"{dist_info}/WHEEL", _utils().encode()),
            ):
                zf.writestr(arc, data)
                records.append((arc, _record_hash(data), str(len(data))))
            record_name = f"{dist_info}/RECORD"
            buf = io.StringIO()
            writer = csv.writer(buf, lineterminator="\n")
            for row in records:
                writer.writerow(row)
            writer.writerow((record_name, "", ""))
            zf.writestr(record_name, buf.getvalue().encode())


def build_wheel(wheel_directory, config_settings=None, metadata_directory=None):
    wheel_directory = pathlib.Path(wheel_directory)
    wheel_directory.mkdir(parents=True, exist_ok=True)
    name = _wheel_name()
    _write_wheel(wheel_directory / name)
    return name


def get_requires_for_build_wheel(config_settings=None):
    return []


def get_requires_for_build_editable(config_settings=None):
    return []


def build_editable(wheel_directory, config_settings=None, metadata_directory=None):
    return build_wheel(wheel_directory, config_settings, metadata_directory)


def get_requires_for_build_sdist(config_settings=None):
    return []


def build_sdist(sdist_directory, config_settings=None):
    sdist_directory = pathlib.Path(sdist_directory)
    sdist_directory.mkdir(parents=True, exist_ok=True)
    name = "w09_700df61318-0.1.0.tar.gz"
    import tarfile

    with tarfile.open(sdist_directory / name, "w:gz") as tf:
        for p in (ROOT / "pyproject.toml", ROOT / "build_backend.py", ROOT / "README.md"):
            tf.add(p, arcname=p.name)
        tf.add(ROOT / PKG, arcname=PKG)
        tf.add(ROOT / "csrc", arcname="csrc")
    return name
