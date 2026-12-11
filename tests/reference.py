"""A deliberately simple single-device reference implementation for tests."""

from __future__ import annotations

import math
from collections import defaultdict

import torch


class ReferenceAdamW:
    """Per-parameter AdamW with global clipping and global skip semantics."""

    def __init__(
        self,
        params,
        lr=1e-3,
        betas=(0.9, 0.999),
        eps=1e-8,
        weight_decay=1e-2,
        max_grad_norm=None,
        skip_nonfinite=True,
    ):
        self.params = list(params)
        self.lr = float(lr)
        self.beta1, self.beta2 = map(float, betas)
        self.eps = float(eps)
        self.weight_decay = float(weight_decay)
        self.max_grad_norm = None if max_grad_norm is None else float(max_grad_norm)
        self.skip_nonfinite = bool(skip_nonfinite)
        self.state = defaultdict(dict)
        self.last_skip = False
        self.last_grad_norm = None

    def _active(self):
        return [
            p for p in self.params if bool(p.requires_grad) and p.grad is not None
        ]

    @torch.no_grad()
    def step(self):
        active = self._active()
        found_inf = any(
            not bool(torch.isfinite(p.grad).all().item()) for p in active
        )
        self.last_skip = bool(found_inf and self.skip_nonfinite)
        self.last_grad_norm = None
        if self.last_skip:
            return

        clip_coef = 1.0
        if self.max_grad_norm is not None:
            total_sq = 0.0
            for p in active:
                total_sq += float(
                    torch.sum(p.grad.detach().to(torch.float64).square()).item()
                )
            total_norm = math.sqrt(total_sq)
            self.last_grad_norm = total_norm
            clip_coef = min(
                1.0, self.max_grad_norm / (total_norm + 1e-6)
            )

        for p in active:
            grad = p.grad
            if clip_coef != 1.0:
                grad.mul_(clip_coef)
            if self.weight_decay:
                p.mul_(1.0 - self.lr * self.weight_decay)

            state = self.state[p]
            if not state:
                state["step"] = torch.zeros((), dtype=torch.float32)
                state["exp_avg"] = torch.zeros_like(p)
                state["exp_avg_sq"] = torch.zeros_like(p)
            state["step"].add_(1.0)
            step = float(state["step"].item())
            bias_correction1 = 1.0 - self.beta1**step
            bias_correction2 = 1.0 - self.beta2**step

            state["exp_avg"].mul_(self.beta1).add_(
                grad, alpha=1.0 - self.beta1
            )
            state["exp_avg_sq"].mul_(self.beta2).addcmul_(
                grad, grad, value=1.0 - self.beta2
            )
            denom = state["exp_avg_sq"].sqrt().div_(
                math.sqrt(bias_correction2)
            )
            denom.add_(self.eps)
            p.addcdiv_(state["exp_avg"], denom, value=-self.lr / bias_correction1)


def fill_deterministic_grads(params, step, seed=1234, scale=1.0):
    """Fill trainable grads, leaving some idle to exercise per-param steps."""

    for index, param in enumerate(params):
        if not param.requires_grad:
            param.grad = None
            continue
        if (step + index) % 7 == 0:
            param.grad = None
            continue
        generator = torch.Generator().manual_seed(seed + 1009 * step + 17 * index)
        grad = torch.randn(
            param.shape, generator=generator, dtype=torch.float32
        ) * scale
        param.grad = grad


def assert_optimizer_matches(reference, sharded, atol=1e-6, rtol=1e-6):
    for index, (expected, actual) in enumerate(zip(reference.params, sharded.params)):
        diff = (expected.detach() - actual.detach()).abs()
        max_abs = float(diff.max().item()) if diff.numel() else 0.0
        assert max_abs <= atol + rtol * float(expected.detach().abs().max().item()), (
            f"parameter {index} differs by {max_abs}"
        )

        expected_state = reference.state.get(expected)
        actual_state = sharded.state.get(actual)
        if expected_state:
            assert actual_state, f"missing optimizer state for parameter {index}"
            for key in ("exp_avg", "exp_avg_sq"):
                state_diff = (
                    expected_state[key].detach() - actual_state[key].detach()
                ).abs()
                state_max = (
                    float(state_diff.max().item()) if state_diff.numel() else 0.0
                )
                state_scale = (
                    float(expected_state[key].detach().abs().max().item())
                    if expected_state[key].numel()
                    else 0.0
                )
                assert state_max <= atol + rtol * state_scale, (
                    f"parameter {index} state {key} differs by {state_max}"
                )
            assert float(expected_state["step"].item()) == float(
                actual_state["step"].item()
            ), f"parameter {index} step counter differs"
        else:
            assert not actual_state or "exp_avg" not in actual_state
