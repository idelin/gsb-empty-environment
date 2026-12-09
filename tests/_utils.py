"""测试共享工具：误差度量与有限值断言。"""

from __future__ import annotations

from typing import Dict

import torch
import unittest


def max_abs_rel_err(actual: torch.Tensor, reference: torch.Tensor) -> Dict[str, float]:
    actual = actual.detach()
    reference = reference.detach()
    abs_err = (actual - reference).abs()
    atol = float(abs_err.max().item())

    # 显著值位置（|ref| >= 1e-3）上的纯相对误差，避免近零值放大比值。
    significant = reference.abs() >= 1e-3
    if bool(significant.any()):
        rtol = float(
            (abs_err[significant] / reference[significant].abs()).max().item()
        )
    else:
        rtol = 0.0

    return {"atol": atol, "rtol": rtol}


def assert_close(
    testcase: unittest.TestCase,
    actual: torch.Tensor,
    reference: torch.Tensor,
    *,
    tol: float,
    label: str,
) -> None:
    err = max_abs_rel_err(actual, reference)
    testcase.assertLessEqual(
        err["atol"], tol, msg=f"{label} 绝对误差 {err['atol']:.3e} > {tol}"
    )
    testcase.assertLessEqual(
        err["rtol"],
        tol,
        msg=f"{label} 相对误差 {err['rtol']:.3e} > {tol}（显著值位置）",
    )
    # 组合容差兜底，保证任意位置（含近零值）都满足 1e-5 级约束。
    violation = (actual - reference).abs() > (
        tol + tol * reference.abs()
    )
    testcase.assertFalse(
        bool(violation.any()),
        msg=f"{label} 存在超出组合容差的位置，数量={int(violation.sum())}",
    )


def assert_finite(tensor: torch.Tensor, name: str) -> None:
    if not torch.isfinite(tensor).all():
        bad = int((~torch.isfinite(tensor)).sum().item())
        raise AssertionError(f"{name} 出现 {bad} 个非有限值（inf/NaN）")


def tolerance_for(dtype: torch.dtype) -> float:
    # float64 严格满足 1e-5 验收线；float32 受限于单精度舍入，给合理余量。
    return 1e-5 if dtype == torch.float64 else 2e-3
