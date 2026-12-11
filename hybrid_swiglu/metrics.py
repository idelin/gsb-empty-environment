"""与单机基准对齐的误差度量。

同时报告绝对误差与相对误差：

* ``abs_max``：逐元素绝对误差最大值；
* ``rel_norm``：误差 Frobenius 范数与参考 Frobenius 范数之比（整体尺度）；
* ``rel_max``：仅在参考值显著（``|ref| >= 1e-3``）的元素上统计的
  逐元素相对误差最大值，避免近零分母放大。
"""
from __future__ import annotations

from typing import Dict

import torch

TOLERANCE = 1.0e-5
SIGNIFICANCE = 1.0e-3


def error_report(
    actual: torch.Tensor, reference: torch.Tensor
) -> Dict[str, float]:
    if actual.shape != reference.shape:
        raise ValueError(
            f"形状不一致: actual={tuple(actual.shape)} "
            f"reference={tuple(reference.shape)}"
        )
    if actual.numel() == 0:
        return {"abs_max": 0.0, "rel_norm": 0.0, "rel_max": 0.0}
    actual_64 = actual.detach().to(torch.float64)
    reference_64 = reference.detach().to(torch.float64)
    diff = actual_64 - reference_64
    abs_max = float(diff.abs().max())
    ref_norm = float(reference_64.norm())
    rel_norm = float(diff.norm() / ref_norm) if ref_norm > 0.0 else abs_max
    significant = reference_64.abs() >= SIGNIFICANCE
    if bool(significant.any()):
        rel_max = float(
            (diff[significant].abs() / reference_64[significant].abs()).max()
        )
    else:
        rel_max = 0.0
    return {"abs_max": abs_max, "rel_norm": rel_norm, "rel_max": rel_max}


def assert_tight(
    actual: torch.Tensor,
    reference: torch.Tensor,
    name: str,
    tolerance: float = TOLERANCE,
) -> Dict[str, float]:
    """硬断言绝对误差与 Frobenius 范数相对误差；``rel_max`` 仅作报告。"""
    report = error_report(actual, reference)
    if report["abs_max"] >= tolerance:
        raise AssertionError(
            f"{name}: 绝对误差 {report['abs_max']:.3e} 超过 {tolerance:.0e}"
        )
    if report["rel_norm"] >= tolerance:
        raise AssertionError(
            f"{name}: 相对范数误差 {report['rel_norm']:.3e} 超过 "
            f"{tolerance:.0e}"
        )
    return report


def format_report(name: str, report: Dict[str, float]) -> str:
    return (
        f"{name:>10s} | abs_max={report['abs_max']:.3e} | "
        f"rel_norm={report['rel_norm']:.3e} | rel_max={report['rel_max']:.3e}"
    )
