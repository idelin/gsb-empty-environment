from __future__ import annotations

from pathlib import Path

from setuptools import Extension, setup


ROOT = Path(__file__).parent

setup(
    ext_modules=[
        Extension(
            "suffix_array._native",
            sources=[str(ROOT / "suffix_array" / "native" / "token_suffix_array.cpp")],
            include_dirs=[str(ROOT / "suffix_array" / "native")],
            language="c++",
            extra_compile_args=["-O3", "-std=c++17", "-DNDEBUG"],
        )
    ]
)
