"""Build configuration for the mc_dtw multichannel DTW package.

The only compiled artifact is ``mc_dtw._native``, a CPython extension built
from the portable C11 kernel in ``native/``.  There are no runtime third
party dependencies; NumPy is only used by the optional benchmark/reference
baseline and tests.

Common builds:
    python setup.py build_ext --inplace     # build next to the package
    pip install -e .                        # editable install
    pip install .                           # regular install
"""
from __future__ import annotations

import os
import sys

from setuptools import Extension, setup

ROOT = os.path.dirname(os.path.abspath(__file__))

# The default kernel keeps the channel sum in strict ascending order so
# that finite inputs are bit-for-bit equivalent to the pure-Python
# reference (and tie/path decisions are identical).  The optional NEON
# fast path in native/dtw_core.c can be enabled with
# CFLAGS="-DMC_DTW_USE_SIMD" if desired; the batch thread pool already
# supplies the required throughput margin.
compile_args = ["-O3", "-std=c11"]
link_args: list[str] = []
if os.name == "posix":
    # pthreads is used by the parallel batch path; on macOS it lives in
    # libSystem and the flag is accepted harmlessly.
    compile_args.append("-pthread")
    link_args.append("-pthread")

if sys.platform == "win32":  # pragma: no cover - the target is macOS/Linux
    compile_args = ["/O2", "/std:c11"]
    link_args = []

native_extension = Extension(
    name="mc_dtw._native",
    sources=[
        os.path.join("native", "_mc_dtw_native.c"),
        os.path.join("native", "dtw_core.c"),
    ],
    include_dirs=[os.path.join(ROOT, "native")],
    extra_compile_args=compile_args,
    extra_link_args=link_args,
    language="c",
    py_limited_api=False,
)

setup(
    name="w09-d5aabb39f9",
    version="0.1.0",
    description=(
        "Batch variable-length multichannel DTW with a Py_buffer C kernel, "
        "Sakoe-Chiba window, cutoff early-abandon and fixed-priority paths"
    ),
    long_description=(
        "Native C extension plus a pure-Python semantic reference for "
        "batch pairwise multichannel sequence elastic matching."
    ),
    python_requires=">=3.10",
    packages=["mc_dtw"],
    ext_modules=[native_extension],
    license="Proprietary",
    classifiers=[
        "Programming Language :: C",
        "Programming Language :: Python :: 3",
        "Programming Language :: Python :: 3.10",
        "Programming Language :: Python :: 3.11",
        "Programming Language :: Python :: 3.12",
        "Programming Language :: Python :: 3.13",
        "Topic :: Scientific/Engineering",
    ],
    extras_require={
        "benchmark": ["numpy>=1.20"],
    },
    zip_safe=False,
)
