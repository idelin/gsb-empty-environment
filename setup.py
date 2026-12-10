"""Build/install configuration for the native GSB graph partitioner.

The C++17 core and the self-contained CPython binding are compiled into the
``gsb_partition._gsb_native`` extension. The binding does not require Python
headers at compile time (it declares the stable ABI subset it uses), but a
normal Python toolchain is still used by setuptools.
"""

import os

from setuptools import Extension, setup

HERE = os.path.dirname(os.path.abspath(__file__))

native_extension = Extension(
    name="gsb_partition._gsb_native",
    sources=[os.path.join("native", "gsb_module.cpp")],
    include_dirs=[os.path.join(HERE, "native")],
    language="c++",
    extra_compile_args=["-std=c++17", "-O3"],
    extra_link_args=["-O3"],
)

setup(
    name="w11-2c2e979d0e",
    version="0.1.0",
    description="Native high-performance balanced K-way graph partitioner (C++17)",
    requires_python=">=3.10",
    packages=["gsb_partition", "w11_2c2e979d0e"],
    py_modules=[
        "graph_partition",
        "solution",
        "fast_partition",
        "native_partition",
        "partition",
        "fast_graph_partition",
        "balanced_graph_partition",
    ],
    ext_modules=[native_extension],
    package_data={"gsb_partition": ["_gsb_native.so"]},
    zip_safe=False,
)
