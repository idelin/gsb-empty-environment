"""Distributed BF16 compute with FP32 master-weight updates.

The stepper is deliberately self-contained: it only needs CPU PyTorch and,
when more than one replica is used, the gloo ``torch.distributed`` backend.
"""

from __future__ import annotations

import contextlib
from collections import OrderedDict
from collections.abc import Iterable, Mapping, Sequence
from typing import Any, Optional

import torch
import torch.distributed as dist
from torch import nn

from ._dist import (
    broadcast_cpu_tensor,
    rank as dist_rank,
    reduce_overflow,
    reduce_overflow_and_count,
    world_size as dist_world_size,
)
from .scale import ScaleState


def _unique_parameters(parameters: Iterable[nn.Parameter]) -> list[nn.Parameter]:
    result: list[nn.Parameter] = []
    seen: set[int] = set()
    for parameter in parameters:
        key = id(parameter)
        if key not in seen:
            seen.add(key)
            result.append(parameter)
    return result


def _optimizer_parameters(optimizer: torch.optim.Optimizer) -> list[nn.Parameter]:
    flattened: list[nn.Parameter] = []
    for group in optimizer.param_groups:
        flattened.extend(group["params"])
    return _unique_parameters(flattened)


def _clone_as_master(reference: torch.Tensor) -> nn.Parameter:
    master = reference.detach().to(device="cpu", dtype=torch.float32).clone()
    return nn.Parameter(master, requires_grad=True)


class DistributedMixedPrecisionStepper:
    """A CPU mixed-precision distributed optimizer-step coordinator.

    ``model`` keeps BF16 working parameters for forward/backward. Optimizer
    updates happen on separate FP32 master parameters. For every micro-batch,
    BF16 gradients are unscaled and accumulated directly in FP32; at
    :meth:`step` the replicas first agree on whether *any* replica saw a
    non-finite gradient, then either skip the update globally or all-reduce
    the FP32 sums and apply one optimizer update.

    The gradient of a micro-batch is treated as the mean over that
    micro-batch. The global update therefore divides the reduced sum by the
    total number of micro-batches processed by all replicas. This makes the
    result independent of how the same logical batch is partitioned into
    replicas and accumulation steps.
    """

    def __init__(
        self,
        model: nn.Module,
        optimizer: Optional[torch.optim.Optimizer] = None,
        master_parameters: Optional[Sequence[torch.Tensor] | Mapping[str, torch.Tensor]] = None,
        accumulation_steps: int = 1,
        process_group: Optional[dist.ProcessGroup] = None,
        initial_scale: float = 65536.0,
        growth_factor: float = 2.0,
        backoff_factor: float = 0.5,
        growth_interval: int = 2000,
        min_scale: float = 1.0,
        max_scale: float = 2.0**30,
        enabled: bool = True,
        normalize: bool = True,
        sync_initial_state: bool = True,
        use_post_accumulate_hooks: bool = True,
        lr: float = 1e-3,
        optimizer_cls: Optional[type[torch.optim.Optimizer]] = None,
        **kwargs: Any,
    ) -> None:
        if "master_params" in kwargs:
            master_parameters = kwargs.pop("master_params")
        if "master_weights" in kwargs:
            master_parameters = kwargs.pop("master_weights")
        if "accum_steps" in kwargs:
            accumulation_steps = kwargs.pop("accum_steps")
        if "grad_accumulation_steps" in kwargs:
            accumulation_steps = kwargs.pop("grad_accumulation_steps")
        if "group" in kwargs:
            process_group = kwargs.pop("group")
        if "pg" in kwargs:
            process_group = kwargs.pop("pg")
        if "init_scale" in kwargs:
            initial_scale = kwargs.pop("init_scale")
        if "loss_scale" in kwargs:
            initial_scale = kwargs.pop("loss_scale")
        if "scale" in kwargs:
            initial_scale = kwargs.pop("scale")
        expected_world_size = kwargs.pop("world_size", None)
        if "num_replicas" in kwargs:
            expected_world_size = kwargs.pop("num_replicas")
        if "replicas" in kwargs:
            expected_world_size = kwargs.pop("replicas")
        if kwargs:
            unknown = ", ".join(sorted(kwargs))
            raise TypeError(f"unexpected keyword argument(s): {unknown}")

        accumulation_steps = int(accumulation_steps)
        if accumulation_steps < 1:
            raise ValueError("accumulation_steps must be at least one")
        if not isinstance(model, nn.Module):
            raise TypeError("model must be a torch.nn.Module")

        self.model = model
        self.process_group = process_group
        self.accumulation_steps = accumulation_steps
        self.normalize = bool(normalize)
        self.enabled = bool(enabled)
        self._rank = dist_rank(process_group)
        self._world_size = dist_world_size(process_group)
        if expected_world_size is not None and int(expected_world_size) != self._world_size:
            raise ValueError(
                f"requested world_size={int(expected_world_size)} but the active "
                f"process group has world_size={self._world_size}"
            )

        self._all_model_parameters = _unique_parameters(
            parameter
            for parameter in model.parameters()
            if parameter.is_floating_point()
        )
        self._trainable_parameters = [
            parameter for parameter in self._all_model_parameters if parameter.requires_grad
        ]
        if not self._trainable_parameters:
            raise ValueError("model has no trainable floating-point parameters")

        self._param_names = self._make_parameter_names()

        (
            self._master_parameters,
            self.optimizer,
        ) = self._prepare_master_parameters_and_optimizer(
            optimizer=optimizer,
            master_parameters=master_parameters,
            lr=lr,
            optimizer_cls=optimizer_cls,
        )
        self._master_by_model_id = {
            id(model_parameter): master
            for model_parameter, master in zip(
                self._trainable_parameters, self._master_parameters
            )
        }

        for parameter in self._all_model_parameters:
            if parameter.device.type != "cpu":
                raise ValueError("DistributedMixedPrecisionStepper only supports CPU tensors")
            parameter.data = parameter.data.to(dtype=torch.bfloat16)

        if sync_initial_state and self._world_size > 1:
            for master in self._master_parameters:
                broadcast_cpu_tensor(master.detach(), group=process_group)

        self._scale_state = ScaleState(
            initial_scale=initial_scale,
            growth_factor=growth_factor,
            backoff_factor=backoff_factor,
            growth_interval=growth_interval,
            min_scale=min_scale,
            max_scale=max_scale,
        )
        if sync_initial_state and self.enabled and self._world_size > 1:
            initial = torch.tensor([self._scale_state.scale], dtype=torch.float64)
            broadcast_cpu_tensor(initial, group=process_group)
            self._scale_state.scale = float(initial.item())

        self._micro_steps = 0
        self._found_inf = False
        self._cycle_gradient_scale = 1.0
        self._backward_active = False
        self._last_step_applied = True
        self._attempts = 0
        self._successful_steps = 0
        self._skipped_steps = 0
        self._hook_handles: list[Any] = []

        if use_post_accumulate_hooks:
            self._install_gradient_hooks()
        self._refresh_low_precision_parameters()

    # ------------------------------------------------------------------
    # Construction helpers
    # ------------------------------------------------------------------
    def _make_parameter_names(self) -> dict[int, str]:
        names: dict[int, str] = {}
        for name, parameter in self.model.named_parameters():
            if parameter.is_floating_point():
                names.setdefault(id(parameter), name)
        return names

    def _prepare_master_parameters_and_optimizer(
        self,
        optimizer: Optional[torch.optim.Optimizer],
        master_parameters: Optional[Sequence[torch.Tensor] | Mapping[str, torch.Tensor]],
        lr: float,
        optimizer_cls: Optional[type[torch.optim.Optimizer]],
    ) -> tuple[list[nn.Parameter], torch.optim.Optimizer]:
        trainable = self._trainable_parameters

        if master_parameters is not None:
            if isinstance(master_parameters, Mapping):
                by_name = [
                    master_parameters.get(self._param_names.get(id(parameter), ""))
                    for parameter in trainable
                ]
                if all(item is not None for item in by_name):
                    supplied = [item for item in by_name if item is not None]
                else:
                    supplied = list(master_parameters.values())
            else:
                supplied = list(master_parameters)
            if len(supplied) != len(trainable):
                raise ValueError(
                    "master_parameters must contain exactly one value per trainable parameter"
                )
            masters = [
                self._validate_master(item, reference)
                for item, reference in zip(supplied, trainable)
            ]
            if optimizer is not None:
                self._bind_optimizer_to_masters(optimizer, masters)
            else:
                optimizer = self._make_optimizer(masters, lr, optimizer_cls)
            return masters, optimizer

        if optimizer is None:
            masters = [_clone_as_master(parameter) for parameter in trainable]
            return masters, self._make_optimizer(masters, lr, optimizer_cls)

        optimizer_params = _optimizer_parameters(optimizer)
        optimizer_ids = {id(parameter) for parameter in optimizer_params}
        model_identity_optimizer = all(id(parameter) in optimizer_ids for parameter in trainable)

        if model_identity_optimizer:
            masters = [_clone_as_master(parameter) for parameter in trainable]
            replacements = {
                id(parameter): master
                for parameter, master in zip(trainable, masters)
            }
            self._rewire_optimizer(optimizer, replacements)
            return masters, optimizer

        if len(optimizer_params) != len(trainable):
            raise ValueError(
                "cannot infer the FP32 master parameters; pass master_parameters "
                "in the same order as trainable model parameters"
            )

        masters: list[nn.Parameter] = []
        replacements: dict[int, nn.Parameter] = {}
        for parameter, reference in zip(optimizer_params, trainable):
            if (
                isinstance(parameter, nn.Parameter)
                and parameter.dtype == torch.float32
                and tuple(parameter.shape) == tuple(reference.shape)
                and parameter.device.type == "cpu"
            ):
                master = parameter
            else:
                master = self._validate_master(parameter, reference)
                replacements[id(parameter)] = master
            masters.append(master)
        if replacements:
            self._rewire_optimizer(optimizer, replacements)
        return masters, optimizer

    def _bind_optimizer_to_masters(
        self,
        optimizer: torch.optim.Optimizer,
        masters: Sequence[nn.Parameter],
    ) -> None:
        optimizer_params = _optimizer_parameters(optimizer)
        optimizer_ids = {id(parameter) for parameter in optimizer_params}
        if all(id(master) in optimizer_ids for master in masters):
            return

        trainable = self._trainable_parameters
        if all(id(parameter) in optimizer_ids for parameter in trainable):
            replacements = {
                id(parameter): master
                for parameter, master in zip(trainable, masters)
            }
            self._rewire_optimizer(optimizer, replacements)
            return

        if len(optimizer_params) == len(masters):
            replacements = {
                id(parameter): master
                for parameter, master in zip(optimizer_params, masters)
                if parameter is not master
            }
            if replacements:
                self._rewire_optimizer(optimizer, replacements)
            return

        raise ValueError(
            "optimizer parameters cannot be matched to the supplied master_parameters"
        )

    def _validate_master(
        self,
        master: torch.Tensor,
        reference: torch.Tensor,
    ) -> nn.Parameter:
        if tuple(master.shape) != tuple(reference.shape):
            raise ValueError(
                f"master parameter shape {tuple(master.shape)} does not match "
                f"model parameter shape {tuple(reference.shape)}"
            )
        if master.device.type != "cpu":
            raise ValueError("master parameters must be CPU tensors")
        if isinstance(master, nn.Parameter) and master.dtype == torch.float32:
            if any(master is parameter for parameter in self._trainable_parameters):
                return _clone_as_master(master)
            if not master.requires_grad:
                master.requires_grad_(True)
            return master
        return _clone_as_master(master)

    def _make_optimizer(
        self,
        masters: list[nn.Parameter],
        lr: float,
        optimizer_cls: Optional[type[torch.optim.Optimizer]],
    ) -> torch.optim.Optimizer:
        cls = optimizer_cls if optimizer_cls is not None else torch.optim.SGD
        return cls(masters, lr=float(lr))

    @staticmethod
    def _rewire_optimizer(
        optimizer: torch.optim.Optimizer,
        replacements: Mapping[int, nn.Parameter],
    ) -> None:
        old_parameters: dict[int, nn.Parameter] = {}
        for group in optimizer.param_groups:
            new_group_parameters = []
            for parameter in group["params"]:
                replacement = replacements.get(id(parameter))
                if replacement is None:
                    new_group_parameters.append(parameter)
                else:
                    old_parameters[id(parameter)] = parameter
                    new_group_parameters.append(replacement)
            group["params"] = new_group_parameters

        for old_id, replacement in replacements.items():
            old_parameter = old_parameters.get(old_id)
            if old_parameter is None or old_parameter is replacement:
                continue
            state = optimizer.state.pop(old_parameter, None)
            if state:
                optimizer.state[replacement] = state

    # ------------------------------------------------------------------
    # Gradient capture
    # ------------------------------------------------------------------
    def _install_gradient_hooks(self) -> None:
        for parameter in self._trainable_parameters:
            register = getattr(parameter, "register_post_accumulate_grad_hook", None)
            if register is None:
                continue

            def hook(_: nn.Parameter, model_parameter: nn.Parameter = parameter) -> None:
                if not self._backward_active:
                    return
                grad = model_parameter.grad
                if grad is not None:
                    self._consume_low_precision_grad(
                        model_parameter, grad
                    )
                    model_parameter.grad = None

            self._hook_handles.append(register(hook))

    def _consume_low_precision_grad(
        self,
        model_parameter: nn.Parameter,
        grad: torch.Tensor,
    ) -> None:
        master = self._master_by_model_id.get(id(model_parameter))
        if master is None:
            return
        if grad.is_sparse:
            grad = grad.to_dense()
        if master.grad is None:
            master.grad = torch.zeros_like(master)
        contribution = grad.detach().to(device="cpu", dtype=torch.float32)
        master.grad.add_(contribution)

    def _consume_pending_gradients(self) -> None:
        for parameter in self._trainable_parameters:
            grad = parameter.grad
            if grad is None:
                continue
            self._consume_low_precision_grad(parameter, grad)
            parameter.grad = None

    def _run_backward(
        self,
        loss: torch.Tensor,
        multiply_scale: bool,
        unscale: bool,
        args: tuple[Any, ...],
        kwargs: dict[str, Any],
    ) -> torch.Tensor:
        if not isinstance(loss, torch.Tensor):
            raise TypeError("loss must be a torch.Tensor")
        if not loss.requires_grad:
            raise ValueError("loss does not require grad")
        if self._world_size > 1 and not dist.is_initialized():
            raise RuntimeError("torch.distributed must be initialized for multiple replicas")

        gradient_scale = self.scale if (self.enabled and unscale) else 1.0
        if self._micro_steps == 0:
            self._cycle_gradient_scale = gradient_scale
        elif gradient_scale != self._cycle_gradient_scale:
            raise ValueError(
                "cannot mix differently scaled gradients in one accumulation cycle"
            )
        scaled_loss = loss * self.scale if (self.enabled and multiply_scale) else loss
        self._backward_active = True
        try:
            scaled_loss.backward(*args, **kwargs)
        finally:
            self._backward_active = False
        self._consume_pending_gradients()
        self._micro_steps += 1
        return scaled_loss

    def backward(
        self,
        loss: torch.Tensor,
        *args: Any,
        scale: bool = True,
        **kwargs: Any,
    ) -> torch.Tensor:
        """Scale ``loss``, run backward, and accumulate FP32 gradients."""

        return self._run_backward(loss, multiply_scale=scale, unscale=scale, args=args, kwargs=kwargs)

    def backward_scaled_loss(self, loss: torch.Tensor, *args: Any, **kwargs: Any) -> torch.Tensor:
        """Backward for a loss that the caller already multiplied by ``scale``."""

        return self._run_backward(loss, multiply_scale=False, unscale=True, args=args, kwargs=kwargs)

    def backward_unscaled_loss(self, loss: torch.Tensor, *args: Any, **kwargs: Any) -> torch.Tensor:
        """Backward without loss scaling (useful for tests and inference-like steps)."""

        return self._run_backward(loss, multiply_scale=False, unscale=False, args=args, kwargs=kwargs)

    accumulate = backward
    backward_scaled = backward_scaled_loss
    backward_unscaled = backward_unscaled_loss

    def scale_loss(self, loss: torch.Tensor) -> torch.Tensor:
        if not self.enabled:
            return loss
        return loss * self.scale

    # ------------------------------------------------------------------
    # Distributed step
    # ------------------------------------------------------------------
    def step(
        self,
        closure: Optional[Any] = None,
        optimizer: Optional[torch.optim.Optimizer] = None,
    ) -> bool:
        """Attempt one optimizer update.

        Returns ``True`` when the update was applied and ``False`` when it was
        skipped. All replicas make the same decision, including when only one
        replica observed a non-finite micro-batch gradient.
        """

        if isinstance(closure, torch.optim.Optimizer):
            if optimizer is None:
                optimizer = closure
            closure = None
        selected_optimizer = optimizer if optimizer is not None else self.optimizer

        if not self._found_inf:
            for master in self._master_parameters:
                grad = master.grad
                if grad is not None and not bool(torch.isfinite(grad).all().item()):
                    self._found_inf = True
                    break

        local_count = self._micro_steps
        has_any_grad = any(master.grad is not None for master in self._master_parameters)
        if (
            self._world_size == 1
            and local_count == 0
            and not has_any_grad
            and not self._found_inf
        ):
            self._last_step_applied = False
            return False

        overflow, total_micro_steps = reduce_overflow_and_count(
            self._found_inf, local_count, group=self.process_group
        )
        self._attempts += 1

        if total_micro_steps == 0 and not overflow:
            self._last_step_applied = False
            return False

        if overflow:
            self._scale_state.on_overflow()
            self._clear_gradients()
            self._skipped_steps += 1
            self._last_step_applied = False
            return False

        for master in self._master_parameters:
            if master.grad is None:
                master.grad = torch.zeros_like(master)

        if self._world_size > 1:
            for master in self._master_parameters:
                dist.all_reduce(master.grad, op=dist.ReduceOp.SUM, group=self.process_group)

        reduced_inf = any(
            not bool(torch.isfinite(master.grad).all().item())
            for master in self._master_parameters
        )
        if reduce_overflow(reduced_inf, group=self.process_group):
            self._scale_state.on_overflow()
            self._clear_gradients()
            self._skipped_steps += 1
            self._last_step_applied = False
            return False

        divisor = float(self._cycle_gradient_scale)
        if self.normalize:
            divisor *= float(total_micro_steps)
        if divisor != 1.0:
            for master in self._master_parameters:
                master.grad.div_(divisor)

        if closure is None:
            selected_optimizer.step()
        else:
            selected_optimizer.step(closure)

        self._refresh_low_precision_parameters()
        self._scale_state.on_success()
        self._clear_gradients()
        self._successful_steps += 1
        self._last_step_applied = True
        return True

    optimizer_step = step

    def unscale_(self) -> None:
        """Consume gradients produced by an externally scaled backward call."""

        had_grad = any(parameter.grad is not None for parameter in self._trainable_parameters)
        if had_grad and self._micro_steps == 0:
            self._cycle_gradient_scale = self.scale
        elif had_grad and self.scale != self._cycle_gradient_scale:
            raise ValueError(
                "cannot mix differently scaled gradients in one accumulation cycle"
            )
        self._consume_pending_gradients()
        if had_grad:
            self._micro_steps += 1

    def update(self) -> float:
        """Compatibility no-op for scaler-style loops; ``step`` already updated."""

        return self.scale

    def _clear_gradients(self) -> None:
        for master in self._master_parameters:
            master.grad = None
        for parameter in self._all_model_parameters:
            parameter.grad = None
        self._micro_steps = 0
        self._found_inf = False
        self._cycle_gradient_scale = 1.0

    def _refresh_low_precision_parameters(self) -> None:
        with torch.no_grad():
            for model_parameter, master in zip(
                self._trainable_parameters, self._master_parameters
            ):
                model_parameter.copy_(master)

    def refresh_low_precision_weights(self) -> None:
        self._refresh_low_precision_parameters()

    sync_low_precision_weights = refresh_low_precision_weights

    def zero_grad(self, set_to_none: bool = True) -> None:
        for parameter in self._all_model_parameters:
            if set_to_none:
                parameter.grad = None
            elif parameter.grad is not None:
                parameter.grad.zero_()
        for master in self._master_parameters:
            if set_to_none:
                master.grad = None
            elif master.grad is not None:
                master.grad.zero_()
        self._micro_steps = 0
        self._found_inf = False
        self._cycle_gradient_scale = 1.0

    # ------------------------------------------------------------------
    # State and properties
    # ------------------------------------------------------------------
    @property
    def scale(self) -> float:
        return self._scale_state.scale

    @scale.setter
    def scale(self, value: float) -> None:
        self._scale_state.scale = min(
            self._scale_state.max_scale,
            max(self._scale_state.min_scale, float(value)),
        )

    @property
    def scale_state(self) -> ScaleState:
        return self._scale_state

    @property
    def current_scale(self) -> float:
        return self.scale

    @property
    def scale_factor(self) -> float:
        return self.scale

    @property
    def loss_scale(self) -> float:
        return self.scale

    @property
    def growth_tracker(self) -> int:
        return self._scale_state.growth_tracker

    @property
    def growth_factor(self) -> float:
        return self._scale_state.growth_factor

    @growth_factor.setter
    def growth_factor(self, value: float) -> None:
        value = float(value)
        if value <= 1.0:
            raise ValueError("growth_factor must be greater than one")
        self._scale_state.growth_factor = value

    @property
    def backoff_factor(self) -> float:
        return self._scale_state.backoff_factor

    @backoff_factor.setter
    def backoff_factor(self, value: float) -> None:
        value = float(value)
        if not (0.0 < value < 1.0):
            raise ValueError("backoff_factor must be in (0, 1)")
        self._scale_state.backoff_factor = value

    @property
    def growth_interval(self) -> int:
        return self._scale_state.growth_interval

    @growth_interval.setter
    def growth_interval(self, value: int) -> None:
        value = int(value)
        if value < 1:
            raise ValueError("growth_interval must be at least one")
        self._scale_state.growth_interval = value

    def get_scale(self) -> float:
        return self.scale

    @property
    def found_inf(self) -> bool:
        return self._found_inf

    @property
    def overflow(self) -> bool:
        return self._found_inf

    @property
    def last_step_applied(self) -> bool:
        return self._last_step_applied

    @property
    def last_step_skipped(self) -> bool:
        return not self._last_step_applied

    step_skipped = last_step_skipped

    @property
    def successful_steps(self) -> int:
        return self._successful_steps

    @property
    def skipped_steps(self) -> int:
        return self._skipped_steps

    @property
    def step_count(self) -> int:
        return self._attempts

    @property
    def micro_steps(self) -> int:
        return self._micro_steps

    @property
    def rank(self) -> int:
        return self._rank

    @property
    def world_size(self) -> int:
        return self._world_size

    @property
    def num_replicas(self) -> int:
        return self._world_size

    @property
    def replicas(self) -> int:
        return self._world_size

    @property
    def grad_accumulation_steps(self) -> int:
        return self.accumulation_steps

    @grad_accumulation_steps.setter
    def grad_accumulation_steps(self, value: int) -> None:
        self.accumulation_steps = int(value)
        if self.accumulation_steps < 1:
            raise ValueError("accumulation_steps must be at least one")

    def set_accumulation_steps(self, value: int) -> None:
        self.grad_accumulation_steps = value

    @property
    def master_parameters(self) -> list[nn.Parameter]:
        return list(self._master_parameters)

    master_weights = master_parameters
    master_params = master_parameters

    @property
    def low_precision_parameters(self) -> list[nn.Parameter]:
        return list(self._trainable_parameters)

    bf16_parameters = low_precision_parameters
    low_precision_params = low_precision_parameters
    bf16_weights = low_precision_parameters

    def named_master_parameters(self) -> OrderedDict[str, nn.Parameter]:
        result: OrderedDict[str, nn.Parameter] = OrderedDict()
        for parameter, master in zip(self._trainable_parameters, self._master_parameters):
            name = self._param_names.get(id(parameter), f"parameter_{len(result)}")
            result[name] = master
        return result

    def persistent_storage_bytes(self) -> int:
        """Bytes held by BF16 working weights and FP32 masters between steps."""

        return int(
            sum(parameter.numel() * parameter.element_size() for parameter in self._all_model_parameters)
            + sum(master.numel() * master.element_size() for master in self._master_parameters)
        )

    def full_precision_duplicate_bytes(self) -> int:
        """Size of two full-precision copies of all trainable parameters."""

        return int(
            2
            * sum(
                parameter.numel() * 4 for parameter in self._trainable_parameters
            )
        )

    def peak_working_set_bytes(self) -> int:
        """Conservative current working-set estimate.

        It counts persistent weights, FP32 accumulated gradients and at most
        one transient BF16 parameter gradient retained by autograd.
        """

        gradient_bytes = sum(
            (master.grad.numel() * master.grad.element_size())
            if master.grad is not None
            else master.numel() * master.element_size()
            for master in self._master_parameters
        )
        largest_bf16_grad = max(
            (parameter.numel() * 2 for parameter in self._trainable_parameters),
            default=0,
        )
        return int(self.persistent_storage_bytes() + gradient_bytes + largest_bf16_grad)

    memory_bytes = peak_working_set_bytes

    def state_dict(self) -> dict[str, Any]:
        masters = {
            name: master.detach().clone()
            for name, master in self.named_master_parameters().items()
        }
        low_precision = {
            name: parameter.detach().clone()
            for name, parameter in self.model.named_parameters()
            if parameter.is_floating_point()
        }
        return {
            "scale": self.scale,
            "growth_tracker": self._scale_state.growth_tracker,
            "attempts": self._attempts,
            "successful_steps": self._successful_steps,
            "skipped_steps": self._skipped_steps,
            "last_step_applied": self._last_step_applied,
            "master_parameters": masters,
            "master_weights": masters,
            "low_precision_parameters": low_precision,
            "bf16_parameters": low_precision,
            "optimizer": self.optimizer.state_dict(),
        }

    def load_state_dict(self, state: Mapping[str, Any]) -> None:
        masters = state.get(
            "master_parameters",
            state.get("master_weights", {}),
        )
        named_masters = self.named_master_parameters()
        for name, master in named_masters.items():
            if name in masters:
                master.copy_(masters[name].to(device="cpu", dtype=torch.float32))

        low_precision = state.get(
            "low_precision_parameters",
            state.get("bf16_parameters", {}),
        )
        for name, parameter in self.model.named_parameters():
            if parameter.is_floating_point() and name in low_precision:
                parameter.copy_(low_precision[name].to(device="cpu", dtype=torch.bfloat16))

        if "optimizer" in state:
            self.optimizer.load_state_dict(state["optimizer"])
        if "scale" in state:
            self._scale_state.scale = min(
                self._scale_state.max_scale,
                max(self._scale_state.min_scale, float(state["scale"])),
            )
        if "growth_tracker" in state:
            self._scale_state.growth_tracker = max(0, int(state["growth_tracker"]))
        self._attempts = int(state.get("attempts", 0))
        self._successful_steps = int(state.get("successful_steps", 0))
        self._skipped_steps = int(state.get("skipped_steps", 0))
        self._last_step_applied = bool(state.get("last_step_applied", True))
        self._refresh_low_precision_parameters()

    trainer_state_dict = state_dict
    load_trainer_state_dict = load_state_dict

    def close(self) -> None:
        for handle in self._hook_handles:
            handle.remove()
        self._hook_handles.clear()

    def __enter__(self) -> "DistributedMixedPrecisionStepper":
        return self

    def __exit__(self, exc_type: Any, exc: Any, traceback: Any) -> None:
        self.close()

    def __del__(self) -> None:
        with contextlib.suppress(Exception):
            self.close()


# Familiar aliases for callers that prefer shorter or more explicit names.
DistributedMixedPrecisionOptimizer = DistributedMixedPrecisionStepper
DistributedMixedPrecisionTrainer = DistributedMixedPrecisionStepper
MixedPrecisionDistributedTrainer = DistributedMixedPrecisionStepper
DistributedBF16Stepper = DistributedMixedPrecisionStepper
DistributedBF16Optimizer = DistributedMixedPrecisionStepper
BF16DistributedOptimizer = DistributedMixedPrecisionStepper
BF16DistributedStepper = DistributedMixedPrecisionStepper
MixedPrecisionStepper = DistributedMixedPrecisionStepper
BF16MasterWeightOptimizer = DistributedMixedPrecisionStepper
BF16MasterWeightStepper = DistributedMixedPrecisionStepper
DistributedAMP = DistributedMixedPrecisionStepper
DistributedMixedPrecisionStep = DistributedMixedPrecisionStepper
SingleProcessReference = DistributedMixedPrecisionStepper
ReferenceMixedPrecisionStepper = DistributedMixedPrecisionStepper


__all__ = [
    "BF16MasterWeightOptimizer",
    "BF16MasterWeightStepper",
    "BF16DistributedOptimizer",
    "BF16DistributedStepper",
    "DistributedAMP",
    "DistributedBF16Optimizer",
    "DistributedBF16Stepper",
    "DistributedMixedPrecisionOptimizer",
    "DistributedMixedPrecisionStep",
    "DistributedMixedPrecisionStepper",
    "DistributedMixedPrecisionTrainer",
    "MixedPrecisionDistributedTrainer",
    "MixedPrecisionStepper",
    "ReferenceMixedPrecisionStepper",
    "SingleProcessReference",
]
