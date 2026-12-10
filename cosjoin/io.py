"""File-based input/output helpers for the cosjoin pipeline."""

from __future__ import annotations

import json
import struct
from pathlib import Path
from typing import Any

import numpy as np

from .core import EdgeSet, _csr_from_coo, _rows_from_sequence, coerce_csr


def _read_csr_binary(path: Path):
    with path.open("rb") as handle:
        magic = handle.read(8)
        if magic != b"CJCSR01\x00":
            raise ValueError(f"Unrecognized binary CSR magic in {path}")
        n, d = struct.unpack("<ii", handle.read(8))
        (nnz,) = struct.unpack("<q", handle.read(8))
        indptr = np.frombuffer(handle.read(4 * (n + 1)), dtype="<i4").copy()
        indices = np.frombuffer(handle.read(4 * nnz), dtype="<i4").copy()
        data = np.frombuffer(handle.read(8 * nnz), dtype="<f8").copy()
    return indptr, indices, data, n, d


def _rows_from_jsonl(path: Path) -> list[Any]:
    rows: list[Any] = []
    with path.open("r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            record = json.loads(line)
            if isinstance(record, dict):
                if "vector" in record:
                    vector = record["vector"]
                    if isinstance(vector, dict):
                        rows.append({int(k): float(v) for k, v in vector.items()})
                    else:
                        rows.append([(int(d), float(w)) for d, w in vector])
                elif "features" in record:
                    features = record["features"]
                    if isinstance(features, dict):
                        rows.append({int(k): float(v) for k, v in features.items()})
                    else:
                        rows.append([(int(d), float(w)) for d, w in features])
                elif "indices" in record and "data" in record:
                    rows.append(list(zip(record["indices"], record["data"])))
                else:
                    raise ValueError(f"Cannot interpret JSONL record keys: {list(record)}")
            else:
                rows.append(record)
    return rows


def load_csr(path: str | Path):
    """Load a sparse vector file and return the canonical CSR tuple."""
    path = Path(path)
    suffix = path.suffix.lower()

    if suffix == ".csr" or suffix == ".cjcsr":
        return _read_csr_binary(path)

    if suffix == ".npz":
        with np.load(path) as archive:
            keys = set(archive.files)
            if {"indptr", "indices", "data"}.issubset(keys):
                indptr = np.asarray(archive["indptr"])
                indices = np.asarray(archive["indices"])
                data = np.asarray(archive["data"])
                n = int(indptr.size - 1)
                if "shape" in keys:
                    shape_arr = np.asarray(archive["shape"]).reshape(-1)
                    n = int(shape_arr[0])
                    n_features = int(shape_arr[1])
                else:
                    n_features = int(indices.max()) + 1 if indices.size else 0
                return indptr, indices, data, n, n_features
            if "X" in keys:
                return coerce_csr(archive["X"])
        raise ValueError(f"No CSR arrays (indptr/indices/data) found in {path}")

    if suffix == ".npy":
        return coerce_csr(np.load(path, allow_pickle=False))

    if suffix in (".jsonl", ".ndjson"):
        rows = _rows_from_jsonl(path)
        row_ids, col_ids, values, n, n_features = _rows_from_sequence(rows)
        return _csr_from_coo(row_ids, col_ids, values, n, n_features)

    if suffix == ".json":
        payload = json.loads(path.read_text(encoding="utf-8"))
        if isinstance(payload, dict) and "indptr" in payload:
            return coerce_csr(payload)
        if isinstance(payload, list):
            row_ids, col_ids, values, n, n_features = _rows_from_sequence(payload)
            return _csr_from_coo(row_ids, col_ids, values, n, n_features)

    raise ValueError(
        f"Unsupported input format {suffix!r}; supported: .npz (CSR arrays), "
        ".jsonl, .json, .npy, .csr"
    )


def save_edges(path: str | Path, edges: EdgeSet) -> None:
    """Write the edge set; format is chosen by output extension."""
    path = Path(path)
    suffix = path.suffix.lower()
    ii, jj, ss = edges.i, edges.j, edges.score

    if suffix == ".npz":
        np.savez_compressed(path, i=ii, j=jj, score=ss, scores=ss)
        return

    if suffix == ".csv":
        with path.open("w", encoding="utf-8", newline="") as handle:
            handle.write("i,j,score\n")
            for a, b, s in zip(ii, jj, ss):
                handle.write(f"{int(a)},{int(b)},{format(float(s), '.17g')}\n")
        return

    if suffix in (".jsonl", ".ndjson", ".json"):
        with path.open("w", encoding="utf-8") as handle:
            for a, b, s in zip(ii, jj, ss):
                handle.write(
                    json.dumps({"i": int(a), "j": int(b), "score": float(s)},
                               separators=(",", ":"))
                )
                handle.write("\n")
        return

    raise ValueError(
        f"Unsupported output format {suffix!r}; use .jsonl, .csv or .npz"
    )


def solve_file(input_path: str | Path, output_path: str | Path,
                threshold: float = 0.85) -> EdgeSet:
    """End-to-end file-to-file pipeline used by the CLI and ``solution.py``."""
    csr = load_csr(input_path)
    from .core import join_csr

    edges = join_csr(csr, threshold)
    save_edges(output_path, edges)
    return edges
