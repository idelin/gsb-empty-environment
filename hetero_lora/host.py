"""Small inference-host facade: adapter registry plus slot batch submission."""

from __future__ import annotations

from typing import Any, Dict, Optional, Sequence

import numpy as np

from .engine import HeteroLoRABatchEngine
from .types import BatchRequest, BatchResult, LoRAAdapter


class MultiAdapterInferenceHost:
    """CPU inference host that mixes adapters of different ranks in one batch.

    Usage::

        host = MultiAdapterInferenceHost(base_weight)
        host.register_adapter(LoRAAdapter(A4, B4, scale=0.5, adapter_id="a4"))
        host.register_adapter(LoRAAdapter(A64, B64, scale=1.0, adapter_id="a64"))
        host.submit("req-1", x1, adapter_id="a4", scale=0.25, slot=2)
        host.submit("req-2", x2)  # no adapter -> base passthrough
        result = host.run_batch()

    ``result.outputs`` follows submission order; ``result.outputs_by_slot``
    follows the explicit slot table.
    """

    def __init__(
        self,
        base_weight: np.ndarray,
        *,
        feature_split: Any = None,
        compute_dtype: Any = None,
    ) -> None:
        self.engine = HeteroLoRABatchEngine(
            base_weight,
            feature_split=feature_split,
            compute_dtype=compute_dtype,
        )
        self._adapters: Dict[str, LoRAAdapter] = {}
        self._pending: list = []
        self._slot_cursor = 0

    @property
    def base_weight(self) -> np.ndarray:
        return self.engine.base_weight

    def register_adapter(self, adapter: LoRAAdapter) -> LoRAAdapter:
        if adapter.adapter_id is None:
            raise ValueError("adapters registered with the host require an explicit adapter_id")
        if adapter.in_features != self.engine.in_features:
            raise ValueError(
                f"adapter {adapter.adapter_id!r} in_features {adapter.in_features} does not "
                f"match base in_features {self.engine.in_features}"
            )
        if adapter.out_features != self.engine.out_features:
            raise ValueError(
                f"adapter {adapter.adapter_id!r} out_features {adapter.out_features} does not "
                f"match base out_features {self.engine.out_features}"
            )
        self._adapters[adapter.adapter_id] = adapter
        return adapter

    def register_adapters(self, adapters: Sequence[LoRAAdapter]) -> None:
        for adapter in adapters:
            self.register_adapter(adapter)

    def get_adapter(self, adapter_id: str) -> LoRAAdapter:
        if adapter_id not in self._adapters:
            raise KeyError(f"adapter {adapter_id!r} is not registered")
        return self._adapters[adapter_id]

    def submit(
        self,
        request_id: Any,
        hidden_states: np.ndarray,
        *,
        adapter_id: Optional[str] = None,
        scale: Optional[float] = None,
        slot: Optional[int] = None,
        length: Optional[int] = None,
        feature_shards: Optional[Sequence[np.ndarray]] = None,
    ) -> BatchRequest:
        """Add one request to the pending batch.

        ``adapter_id=None`` (or a registered rank-0 adapter) means base
        passthrough.  When ``slot`` is omitted requests receive consecutive
        slots in submission order.
        """
        adapter = None if adapter_id is None else self.get_adapter(adapter_id)
        if slot is None:
            slot = self._slot_cursor
            self._slot_cursor += 1
        request = BatchRequest(
            hidden_states=hidden_states,
            adapter=adapter,
            scale=scale,
            request_id=request_id,
            slot=slot,
            length=length,
            feature_shards=feature_shards,
        )
        self._pending.append(request)
        return request

    def add_request(self, request: BatchRequest) -> BatchRequest:
        if request.slot is None:
            object.__setattr__(request, "slot", self._slot_cursor)
            self._slot_cursor += 1
        self._pending.append(request)
        return request

    def clear(self) -> None:
        self._pending.clear()
        self._slot_cursor = 0

    def run_batch(self, *, clear: bool = True) -> BatchResult:
        """Run all pending requests through the aligned engine."""
        if not self._pending:
            raise RuntimeError("no pending requests in this host batch")
        result = self.engine.forward(self._pending)
        if clear:
            self.clear()
        return result

    def flush(self) -> BatchResult:
        return self.run_batch()
