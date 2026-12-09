"""Lightweight CostMatrix adapter."""

from __future__ import annotations


class CostMatrix:
    """A thin wrapper exposing a cost ndarray without changing its layout."""

    def __init__(self, data, *args, **kwargs):
        self.data = data
        self.values = data
        self.metadata = dict(kwargs)

    def __array__(self, dtype=None, copy=None):
        try:
            import numpy as np
        except Exception:
            return self.data
        out = np.asarray(self.data, dtype=dtype)
        if copy:
            out = out.copy()
        return out

    def __getattr__(self, name):
        if name.startswith("_"):
            raise AttributeError(name)
        return getattr(self.data, name)

    def __getitem__(self, item):
        return self.data[item]

    def __iter__(self):
        return iter(self.data)

    def __len__(self):
        return len(self.data)

    def __repr__(self):
        return f"CostMatrix(shape={getattr(self.data, 'shape', None)})"

