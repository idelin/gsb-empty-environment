"""Minimal PEP 517/660 backend with no external build dependencies."""

from __future__ import annotations

import base64
import hashlib
import os
from pathlib import Path
import zipfile

NAME = "w09-fd12e65c49"
DIST = "w09_fd12e65c49"
VERSION = "0.1.0"
ROOT = Path(__file__).resolve().parent


def _metadata() -> str:
    return (
        "Metadata-Version: 2.1\n"
        f"Name: {NAME}\n"
        f"Version: {VERSION}\n"
        "Summary: Dependency-free batched entropy-regularised optimal transport\n"
        "Requires-Python: >=3.10\n"
    )


def _wheel_metadata() -> str:
    return (
        "Wheel-Version: 1.0\n"
        "Generator: w09-fd12e65c49 in-tree backend\n"
        "Root-Is-Purelib: true\n"
        "Tag: py3-none-any\n"
    )


def _dist_info() -> str:
    return f"{DIST}-{VERSION}.dist-info"


def _hash(data: bytes) -> str:
    digest = hashlib.sha256(data).digest()
    return "sha256=" + base64.urlsafe_b64encode(digest).decode().rstrip("=")


def _package_files() -> list[Path]:
    files: list[Path] = []
    for directory in (ROOT / "w09_fd12e65c49", ROOT / "entropy_ot",
                      ROOT / "gsb_ot"):
        if not directory.is_dir():
            continue
        for path in sorted(directory.rglob("*")):
            if path.is_file() and path.suffix in (
                ".py", ".c", ".h", ".so", ".dylib", ".dll",
            ):
                files.append(path)
    return files


def get_requires_for_build_wheel(config_settings=None):
    return []


def get_requires_for_build_editable(config_settings=None):
    return []


def get_requires_for_build_sdist(config_settings=None):
    return []


def prepare_metadata_for_build_wheel(metadata_directory, config_settings=None):
    target = Path(metadata_directory) / _dist_info()
    target.mkdir(parents=True, exist_ok=True)
    (target / "METADATA").write_text(_metadata(), encoding="utf-8")
    (target / "WHEEL").write_text(_wheel_metadata(), encoding="utf-8")
    return target.name


prepare_metadata_for_build_editable = prepare_metadata_for_build_wheel


def build_wheel(wheel_directory, config_settings=None, metadata_directory=None):
    filename = f"{DIST}-{VERSION}-py3-none-any.whl"
    target = Path(wheel_directory) / filename
    dist_info = _dist_info()
    records: list[tuple[str, str, str]] = []

    with zipfile.ZipFile(target, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for path in _package_files():
            rel = str(path.relative_to(ROOT)).replace(os.sep, "/")
            data = path.read_bytes()
            zf.writestr(rel, data)
            records.append((rel, _hash(data), str(len(data))))

        for name, text in (
            ("METADATA", _metadata()),
            ("WHEEL", _wheel_metadata()),
        ):
            rel = f"{dist_info}/{name}"
            zf.writestr(rel, text)
            records.append(
                (rel, _hash(text.encode()), str(len(text.encode())))
            )

        record_name = f"{dist_info}/RECORD"
        lines = "\n".join(
            f"{path},{digest},{size}" for path, digest, size in records
        ) + f"\n{record_name},,\n"
        zf.writestr(record_name, lines)
    return filename


def build_editable(wheel_directory, config_settings=None, metadata_directory=None):
    # A regular wheel is a valid editable artifact for this small, source-only
    # package and keeps offline installation deterministic.
    return build_wheel(wheel_directory, config_settings, metadata_directory)


def build_sdist(sdist_directory, config_settings=None):
    raise NotImplementedError("source distributions are not provided")

