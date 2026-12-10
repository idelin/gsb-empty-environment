"""Setuptools entry point.

The native engine is a ctypes-loaded shared library that is either shipped
prebuilt under ``cosjoin/_lib`` or compiled on demand from
``cosjoin/native/cosjoin.cpp`` (see ``cosjoin/_build.py``), so no C
extension build is required at install time.
"""

from setuptools import setup

setup()
