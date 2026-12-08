from pathlib import Path

from setuptools import Extension, setup

ROOT = Path(__file__).resolve().parent


setup(
    name="waveform-conformal-decimation",
    version="1.0.0",
    description="Native high-performance conformal polyline decimation for waveform hosts",
    long_description=(ROOT / "README.md").read_text(encoding="utf-8"),
    long_description_content_type="text/markdown",
    python_requires=">=3.10",
    packages=["waveform_decimator"],
    package_data={"waveform_decimator": ["py.typed"]},
    ext_modules=[
        Extension(
            name="waveform_decimator._native",
            sources=[
                "waveform_decimator/_native.c",
                "waveform_decimator/rdp_core.c",
            ],
            extra_compile_args=[
                "-O3",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-ffp-contract=off",
            ],
        )
    ],
    install_requires=[],
    classifiers=[
        "Programming Language :: Python :: 3",
        "Programming Language :: C",
        "Topic :: Scientific/Engineering",
    ],
)
