"""Offline mathematical check for core.py using a small NumPy torch shim.

This script is only a local verification aid for hosts without PyTorch.  The
supported acceptance path remains tests/test_vocab_parallel_loss.py with torch.
"""

from __future__ import annotations

import contextlib
import sys
import types
from pathlib import Path

import numpy as np


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))


class Tensor(np.ndarray):
    @property
    def device(self) -> str:
        return "cpu"

    def __new__(cls, data=None, dtype=None):
        if data is None:
            data = np.zeros(())
        array = np.asarray(data)
        if dtype is not None:
            array = array.astype(_dtype(dtype), copy=False)
        return array.view(cls)

    def to(self, dtype=None, device=None):
        if dtype is None:
            return self
        target = _dtype(dtype)
        if self.dtype == target:
            return self
        return self.astype(target)

    def is_floating_point(self) -> bool:
        return np.issubdtype(self.dtype, np.floating)

    def is_integer(self) -> bool:
        return np.issubdtype(self.dtype, np.integer)

    def amax(self, dim=None, keepdim=False):
        return Tensor(np.amax(self, axis=dim, keepdims=keepdim))

    def unsqueeze(self, dim):
        return Tensor(np.expand_dims(self, axis=dim))

    def transpose(self, *axes):
        if len(axes) == 2:
            axis_a, axis_b = axes
            order = list(range(self.ndim))
            order[axis_a], order[axis_b] = order[axis_b], order[axis_a]
            axes = tuple(order)
        elif len(axes) == 1 and isinstance(axes[0], (tuple, list)):
            axes = tuple(axes[0])
        elif not axes:
            axes = tuple(range(self.ndim - 1, -1, -1))
        else:
            axes = tuple(axes)
        return Tensor(np.ndarray.transpose(self, axes))

    def t(self):
        return self.transpose()

    def reshape(self, *shape):
        if len(shape) == 1 and isinstance(shape[0], (tuple, list)):
            shape = tuple(shape[0])
        return Tensor(np.reshape(self, shape))

    def flatten(self):
        return self.reshape(-1)

    def sum(self, dim=None, keepdim=False, dtype=None):
        return Tensor(
            np.sum(
                np.asarray(self),
                axis=dim,
                keepdims=keepdim,
                dtype=_dtype(dtype) if dtype else None,
            )
        )

    def exp(self):
        return Tensor(np.exp(self))

    def log(self):
        return Tensor(np.log(self))

    def exp_(self):
        np.exp(self, out=self)
        return self

    def sub_(self, other):
        np.subtract(self, other, out=self)
        return self

    def add_(self, other):
        np.add(self, other, out=self)
        return self

    def mul_(self, other):
        np.multiply(self, other, out=self)
        return self

    def clamp_min(self, minimum):
        return Tensor(np.maximum(self, minimum))

    def clamp_max(self, maximum):
        return Tensor(np.minimum(self, maximum))

    def item(self):
        return self[()]

    def numel(self):
        return self.size

    def all(self):
        return Tensor(np.all(np.asarray(self)))

    def any(self):
        return Tensor(np.any(np.asarray(self)))

    def nonzero(self, as_tuple=False):
        return Tensor(np.argwhere(self))


def _dtype(dtype):
    mapping = {
        np.float16: np.float16,
        np.float32: np.float32,
        np.float64: np.float64,
        np.int64: np.int64,
        np.int32: np.int32,
        np.bool_: np.bool_,
    }
    return mapping.get(dtype, dtype)


torch_module = types.ModuleType("torch")
torch_module.Tensor = Tensor
torch_module.float16 = np.float16
torch_module.float32 = np.float32
torch_module.float64 = np.float64
torch_module.long = np.int64
torch_module.int64 = np.int64
torch_module.int32 = np.int32
torch_module.bool = np.bool_


def _tensor(data, dtype=None, device=None):
    return Tensor(data, dtype=dtype)


def _zeros(*shape, dtype=None, device=None):
    if len(shape) == 1 and isinstance(shape[0], (tuple, list)):
        shape = tuple(shape[0])
    return Tensor(np.zeros(shape, dtype=_dtype(dtype) if dtype else np.float32))


def _full(shape, fill, dtype=None, device=None):
    if isinstance(shape, int):
        shape = (shape,)
    return Tensor(np.full(shape, fill, dtype=_dtype(dtype) if dtype else np.float32))


def _zeros_like(value, dtype=None, device=None):
    return Tensor(np.zeros_like(np.asarray(value), dtype=_dtype(dtype) if dtype else None))


def _matmul(left, right):
    return Tensor(np.matmul(np.asarray(left), np.asarray(right)))


def _stack(tensors, dim=0):
    return Tensor(np.stack([np.asarray(tensor) for tensor in tensors], axis=dim))


def _exp(value):
    return Tensor(np.exp(np.asarray(value)))


def _log(value):
    return Tensor(np.log(np.asarray(value)))


def _logsumexp(value, dim=None):
    array = np.asarray(value, dtype=np.float64)
    maximum = np.max(array, axis=dim, keepdims=True)
    result = maximum + np.log(np.sum(np.exp(array - maximum), axis=dim, keepdims=True))
    return Tensor(np.squeeze(result, axis=dim))


def _clamp_min(value, minimum):
    return Tensor(np.maximum(np.asarray(value), minimum))


def _clamp_max(value, maximum):
    return Tensor(np.minimum(np.asarray(value), maximum))


def _clamp_max_(value, max=None, maximum=None, out=None):
    bound = max if max is not None else maximum
    np.minimum(np.asarray(value), bound, out=out if out is not None else value)
    return value


def _isfinite(value):
    return Tensor(np.isfinite(np.asarray(value)))


def _nonzero(value, as_tuple=False):
    return Tensor(np.argwhere(np.asarray(value)))


def _no_grad(decorated=None):
    if decorated is None:
        return lambda function: function
    return decorated


torch_module.as_tensor = _tensor
torch_module.zeros = _zeros
torch_module.full = _full
torch_module.zeros_like = _zeros_like
torch_module.matmul = _matmul
torch_module.stack = _stack
torch_module.exp = _exp
torch_module.log = _log
torch_module.logsumexp = _logsumexp
torch_module.clamp_min = _clamp_min
torch_module.clamp_max = _clamp_max
torch_module.clamp_max_ = _clamp_max_
torch_module.isfinite = _isfinite
torch_module.nonzero = _nonzero
torch_module.no_grad = _no_grad


autograd_module = types.ModuleType("torch.autograd")


class _Function:
    @staticmethod
    def apply(*args, **kwargs):
        raise RuntimeError("numpy check calls core helpers directly")


autograd_module.Function = _Function
function_module = types.ModuleType("torch.autograd.function")
function_module.FunctionCtx = object
autograd_module.function = function_module


nn_module = types.ModuleType("torch.nn")


class _Module:
    def __init__(self, *args, **kwargs):
        pass


class _Parameter(Tensor):
    pass


nn_module.Module = _Module
nn_module.Parameter = _Parameter
nn_module.ParameterList = list
nn_module.ModuleList = list

sys.modules["torch"] = torch_module
sys.modules["torch.autograd"] = autograd_module
sys.modules["torch.autograd.function"] = function_module
sys.modules["torch.nn"] = nn_module
torch_module.autograd = autograd_module
torch_module.nn = nn_module

from vocab_parallel_loss.core import (  # noqa: E402
    _LossConfig,
    _backward_loss,
    _forward_loss,
    split_vocab_sizes,
)


def reference_numpy(hidden, weights, targets, ignore_index, eps, z_weight, reduction):
    h = np.asarray(hidden, dtype=np.float64)
    weight_list = [np.asarray(weight, dtype=np.float64) for weight in weights]
    full_weight = np.concatenate(weight_list, axis=0)
    logits = h @ full_weight.T
    num_tokens, vocab_size = logits.shape
    valid = np.asarray(targets) != ignore_index
    valid_count = int(valid.sum())

    if valid_count == 0:
        return 0.0, np.zeros_like(h), [np.zeros_like(weight) for weight in weight_list]

    maximum = logits.max(axis=1)
    log_partition = maximum + np.log(
        np.sum(np.exp(logits - maximum[:, None]), axis=1)
    )
    log_probabilities = logits - log_partition[:, None]
    target_index = np.arange(num_tokens)[valid]
    target_values = np.asarray(targets)[valid].astype(np.int64)
    cross_entropy = np.zeros(num_tokens, dtype=np.float64)
    cross_entropy[valid] = -(
        (1.0 - eps) * log_probabilities[target_index, target_values]
        + eps * log_probabilities[valid].mean(axis=1)
    )
    token_loss = cross_entropy + z_weight * log_partition**2
    loss = (
        token_loss[valid].mean()
        if reduction == "mean"
        else token_loss[valid].sum()
    )

    probabilities = np.exp(logits - log_partition[:, None])
    grad_logits = np.zeros_like(logits)
    coefficient = 1.0 + 2.0 * z_weight * log_partition
    for token in np.nonzero(valid)[0]:
        grad_logits[token] = (
            probabilities[token] * coefficient[token] - eps / vocab_size
        )
        grad_logits[token, int(targets[token])] -= 1.0 - eps
    if reduction == "mean":
        grad_logits /= valid_count

    grad_hidden = grad_logits @ full_weight
    grad_full_weight = grad_logits.T @ h
    cuts = np.cumsum(split_vocab_sizes(vocab_size, len(weights)))[:-1]
    grad_weights = np.split(grad_full_weight, cuts, axis=0)
    return float(loss), grad_hidden, list(grad_weights)


def make_arrays(num_shards, vocab_size, num_tokens, hidden_dim, seed, dtype, scenario):
    rng = np.random.default_rng(seed)
    hidden = rng.standard_normal((num_tokens, hidden_dim)).astype(dtype)
    if scenario == "extreme":
        magnitudes = np.logspace(-18, 18, num_tokens * hidden_dim)
        signs = rng.choice(np.array([-1.0, 1.0]), size=num_tokens * hidden_dim)
        hidden = (hidden.reshape(-1) * magnitudes * signs).reshape(num_tokens, hidden_dim).astype(dtype)

    sizes = split_vocab_sizes(vocab_size, num_shards)
    weights = [
        (rng.standard_normal((width, hidden_dim)) * 0.35).astype(dtype)
        for width in sizes
    ]
    targets = rng.integers(0, vocab_size, size=num_tokens, dtype=np.int64)
    if scenario == "all_ignore":
        targets[:] = IGNORE
    elif scenario == "empty_shard":
        targets[:] = rng.integers(0, sizes[0], size=num_tokens, dtype=np.int64)
    elif scenario == "sparse_ignore":
        targets[rng.random(num_tokens) < 0.25] = IGNORE
    return hidden, weights, targets, sizes


IGNORE = -100


def check_case(num_shards, vocab_size, scenario, dtype=np.float64, tolerance=1e-8):
    hidden_np, weights_np, targets_np, sizes = make_arrays(
        num_shards,
        vocab_size,
        num_tokens=10,
        hidden_dim=8,
        seed=5000 + num_shards * 101 + vocab_size + len(scenario) * 17,
        dtype=dtype,
        scenario=scenario,
    )
    eps = 0.1
    z_weight = 1e-4
    config = _LossConfig(IGNORE, eps, z_weight, "mean")

    hidden = Tensor(hidden_np)
    weights = [Tensor(weight) for weight in weights_np]
    targets = Tensor(targets_np)

    loss_tensor, state = _forward_loss(hidden, targets, weights, config)
    grad_hidden_tensor, grad_weights_tensor = _backward_loss(
        hidden, weights, state, Tensor(1.0)
    )

    ref_loss, ref_hidden_grad, ref_weight_grads = reference_numpy(
        hidden_np, weights_np, targets_np, IGNORE, eps, z_weight, "mean"
    )

    got_loss = float(np.asarray(loss_tensor))
    got_hidden_grad = np.asarray(grad_hidden_tensor, dtype=np.float64)
    got_weight_grads = [
        np.asarray(grad, dtype=np.float64) for grad in grad_weights_tensor
    ]

    assert np.isfinite(got_loss), (num_shards, vocab_size, scenario, "loss")
    assert np.isfinite(got_hidden_grad).all(), (num_shards, vocab_size, scenario, "h grad")
    assert all(np.isfinite(grad).all() for grad in got_weight_grads), "w grad"

    loss_error = abs(got_loss - ref_loss)
    loss_scale = max(1.0, abs(ref_loss))
    hidden_relative = np.max(np.abs(got_hidden_grad - ref_hidden_grad)) / max(
        1.0, np.max(np.abs(ref_hidden_grad))
    )
    weight_relative = max(
        np.max(np.abs(got - ref)) / max(1.0, np.max(np.abs(ref)))
        for got, ref in zip(got_weight_grads, ref_weight_grads)
    )
    loss_relative = loss_error / loss_scale

    if max(loss_relative, hidden_relative, weight_relative) > tolerance:
        raise AssertionError(
            f"mismatch K={num_shards} V={vocab_size} scenario={scenario} dtype={dtype}: "
            f"loss {got_loss!r} vs {ref_loss!r} rel={loss_relative:.3e}; "
            f"hidden rel={hidden_relative:.3e}; weight rel={weight_relative:.3e}"
        )


def main() -> int:
    scenarios = ["random", "sparse_ignore", "empty_shard", "all_ignore", "extreme"]
    count = 0
    for num_shards in range(2, 9):
        for vocab_size in [11, 37, 101]:
            for scenario in scenarios:
                check_case(num_shards, vocab_size, scenario)
                count += 1
    for num_shards in [2, 4, 8]:
        for scenario in ["random", "extreme", "all_ignore"]:
            check_case(num_shards, 53, scenario, dtype=np.float32, tolerance=2e-5)
            count += 1
    print(f"NUMPY_MATH_CHECK_OK cases={count}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
