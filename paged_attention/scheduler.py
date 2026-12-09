"""Paged-cache request scheduler with prefill/decode mixing and preemption."""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass, field
from enum import Enum
from numbers import Integral
from typing import Hashable, Optional, Sequence

import torch

from .cache import PagedKVCache


class RequestStatus(str, Enum):
    WAITING = "waiting"
    RUNNING = "running"
    PREFILLING = "prefilling"
    DECODING = "decoding"
    PREEMPTED = "preempted"
    FINISHED = "finished"


@dataclass
class SchedulerConfig:
    max_num_seqs: int = 64
    max_num_batched_tokens: int = 4096
    max_model_len: int = 8192
    prefill_chunk_size: Optional[int] = None


@dataclass
class RequestState:
    request_id: Hashable
    prompt_len: int
    max_new_tokens: int
    priority: int = 0
    arrival: int = 0
    computed_tokens: int = 0
    generated_tokens: int = 0
    status: RequestStatus = RequestStatus.WAITING
    prompt_token_ids: Optional[list[int]] = None
    shared_prefix: Optional[Hashable] = None
    shared_prefix_len: Optional[int] = None
    preemptions: int = 0

    @property
    def sequence_length(self) -> int:
        return self.prompt_len + self.generated_tokens

    @property
    def is_prefill(self) -> bool:
        return self.computed_tokens < self.sequence_length

    @property
    def needs_decode(self) -> bool:
        return self.generated_tokens < self.max_new_tokens

    @property
    def finished(self) -> bool:
        return self.status == RequestStatus.FINISHED


@dataclass
class ScheduledRequest:
    request_id: Hashable
    query_start: int
    num_query_tokens: int
    is_prefill: bool
    status: RequestStatus
    priority: int = 0


@dataclass
class ScheduleBatch:
    requests: list[ScheduledRequest] = field(default_factory=list)

    @property
    def request_ids(self) -> list[Hashable]:
        return [request.request_id for request in self.requests]

    @property
    def query_starts(self) -> list[int]:
        return [request.query_start for request in self.requests]

    @property
    def query_lens(self) -> list[int]:
        return [request.num_query_tokens for request in self.requests]

    @property
    def num_prefill_tokens(self) -> int:
        return sum(
            request.num_query_tokens for request in self.requests if request.is_prefill
        )

    @property
    def num_decode_tokens(self) -> int:
        return sum(
            request.num_query_tokens for request in self.requests if not request.is_prefill
        )

    @property
    def num_scheduled_tokens(self) -> int:
        return sum(request.num_query_tokens for request in self.requests)

    @property
    def num_prefill_seqs(self) -> int:
        return sum(request.is_prefill for request in self.requests)

    @property
    def num_decode_seqs(self) -> int:
        return sum(not request.is_prefill for request in self.requests)

    def positions(self, device: Optional[torch.device] = None) -> list[torch.Tensor]:
        return [
            torch.arange(
                request.query_start,
                request.query_start + request.num_query_tokens,
                dtype=torch.long,
                device=device,
            )
            for request in self.requests
        ]

    def __len__(self) -> int:
        return len(self.requests)

    def __iter__(self):
        return iter(self.requests)

    @property
    def is_empty(self) -> bool:
        return not self.requests

    def to_dict(self) -> dict:
        return {
            "request_ids": self.request_ids,
            "query_starts": self.query_starts,
            "query_lens": self.query_lens,
            "num_prefill_tokens": self.num_prefill_tokens,
            "num_decode_tokens": self.num_decode_tokens,
        }


class PagedScheduler:
    """Schedule mixed prefill/decode work in a paged-cache host.

    The scheduler owns request lifecycle state.  Cache page allocation happens
    when the model writes KV rows (via ``PagedKVCache.append``), so a scheduled
    request can never over-reserve physical pages.  Preemption and abort release
    every page owned by the affected branch immediately.
    """

    def __init__(
        self,
        cache: Optional[PagedKVCache] = None,
        config: Optional[SchedulerConfig | dict] = None,
    ) -> None:
        self.cache = cache
        if config is None:
            config = SchedulerConfig()
        elif isinstance(config, dict):
            config = SchedulerConfig(**config)
        self.config = config
        self._requests: dict[Hashable, RequestState] = {}
        self._waiting: deque[Hashable] = deque()
        self._arrival = 0
        self._next_request_id = 0
        self._last_batch: Optional[ScheduleBatch] = None
        self._total_preemptions = 0
        self._total_scheduled_tokens = 0
        self._scheduled_now: set[Hashable] = set()

    def _auto_id(self) -> int:
        while (
            self._next_request_id in self._requests
            or (
                self.cache is not None
                and self.cache.has_request(self._next_request_id)
            )
        ):
            self._next_request_id += 1
        request_id = self._next_request_id
        self._next_request_id += 1
        return request_id

    @property
    def num_requests(self) -> int:
        return sum(not state.finished for state in self._requests.values())

    @property
    def waiting_count(self) -> int:
        return len(self._waiting)

    @property
    def stats(self) -> dict[str, int]:
        active = [
            state
            for state in self._requests.values()
            if not state.finished
        ]
        return {
            "num_requests": len(active),
            "waiting": len(self._waiting),
            "running": sum(
                state.status
                in (
                    RequestStatus.RUNNING,
                    RequestStatus.PREFILLING,
                    RequestStatus.DECODING,
                )
                for state in active
            ),
            "total_preemptions": self._total_preemptions,
            "total_scheduled_tokens": self._total_scheduled_tokens,
        }

    def add_request(
        self,
        request_id: Optional[Hashable] = None,
        prompt_len: int | torch.Tensor | Sequence[int] = 0,
        max_new_tokens: int = 1,
        *,
        max_tokens: Optional[int] = None,
        prompt_tokens=None,
        prompt_token_ids=None,
        priority: int = 0,
        shared_prefix: Optional[Hashable] = None,
        prefix_len: Optional[int] = None,
    ) -> Hashable:
        """Add a request and put it in the waiting queue.

        ``prompt_len`` may also be a token-id tensor/sequence.  The scheduler
        stores token ids only for compatibility; KV values are written by the
        model after the batch is scheduled.
        """

        token_ids = prompt_token_ids if prompt_token_ids is not None else prompt_tokens
        if torch.is_tensor(prompt_len) and prompt_len.numel() == 1:
            prompt_len = int(prompt_len.item())
        if isinstance(prompt_len, Integral):
            prompt_len = int(prompt_len)
        if not isinstance(prompt_len, int) and token_ids is None:
            token_ids = prompt_len
            prompt_len = len(token_ids)
        elif token_ids is not None and int(prompt_len) == 0:
            prompt_len = len(token_ids)
        length = int(prompt_len)
        if max_tokens is not None:
            max_new_tokens = int(max_tokens)
        if length < 0 or int(max_new_tokens) < 0:
            raise ValueError("prompt and generation lengths must be non-negative")
        if length + int(max_new_tokens) > self.config.max_model_len:
            raise ValueError("request exceeds max_model_len")
        if request_id is None:
            request_id = self._auto_id()
        if request_id in self._requests:
            raise ValueError(f"request_id {request_id!r} already exists")
        if self.cache is not None and self.cache.has_request(request_id):
            raise ValueError(f"request_id {request_id!r} already exists in cache")
        if token_ids is not None:
            if hasattr(token_ids, "tolist"):
                token_ids = token_ids.tolist()
            token_ids = [int(v) for v in token_ids]
            if len(token_ids) != length:
                raise ValueError("prompt token ids disagree with prompt_len")

        state = RequestState(
            request_id=request_id,
            prompt_len=length,
            max_new_tokens=int(max_new_tokens),
            priority=int(priority),
            arrival=self._arrival,
            status=RequestStatus.WAITING,
            prompt_token_ids=token_ids,
            shared_prefix=shared_prefix,
            shared_prefix_len=prefix_len,
        )
        self._arrival += 1
        self._requests[request_id] = state
        self._waiting.append(request_id)
        if self.cache is not None:
            self.cache.create_request(request_id)
        return request_id

    add = add_request
    submit = add_request

    def _check_capacity(
        self,
        state: RequestState,
        target_length: int,
        *,
        allow_preempt: bool,
    ) -> bool:
        if self.cache is None:
            return True
        if target_length > self.cache.num_blocks * self.cache.page_size:
            return False
        if self.cache.has_request(state.request_id):
            if self.cache.would_fit(state.request_id, target_length):
                return True
            needed = (
                self.cache.required_blocks(target_length)
                - len(self.cache.block_table(state.request_id))
            )
        else:
            needed = self.cache.required_blocks(target_length)
        while True:
            if needed <= self.cache.free_block_count:
                return True
            if not allow_preempt:
                return False
            victims = [
                candidate
                for candidate in self._requests.values()
                if candidate.request_id != state.request_id
                and candidate.request_id not in self._scheduled_now
                and candidate.status
                in (
                    RequestStatus.RUNNING,
                    RequestStatus.PREFILLING,
                    RequestStatus.DECODING,
                )
            ]
            if not victims:
                return False
            victim = min(
                victims,
                key=lambda candidate: (candidate.priority, -candidate.arrival),
            )
            self.preempt(victim.request_id)

    def _ensure_cache_request(self, state: RequestState) -> None:
        if self.cache is None:
            return
        if not self.cache.has_request(state.request_id):
            self.cache.create_request(state.request_id)
        if (
            state.shared_prefix is not None
            and not self.cache.block_table(state.request_id)
        ):
            prefix_len = (
                state.shared_prefix_len
                if state.shared_prefix_len is not None
                else self.cache.sequence_length(state.shared_prefix)
            )
            self.cache.share_prefix(
                state.shared_prefix, state.request_id, prefix_len
            )
            state.computed_tokens = max(state.computed_tokens, int(prefix_len))

    def _mark_preempted(self, state: RequestState) -> None:
        if self.cache is not None:
            self.cache.preempt(state.request_id, missing_ok=True)
        state.computed_tokens = 0
        state.status = RequestStatus.PREEMPTED
        state.preemptions += 1
        self._total_preemptions += 1

    def preempt(self, request_id: Hashable) -> None:
        state = self._requests[request_id]
        self._mark_preempted(state)
        state.status = RequestStatus.WAITING
        if request_id not in self._waiting:
            self._waiting.appendleft(request_id)

    preempt_request = preempt

    def schedule(
        self,
        *,
        max_num_batched_tokens: Optional[int] = None,
        max_num_seqs: Optional[int] = None,
    ) -> ScheduleBatch:
        token_budget = int(
            max_num_batched_tokens
            if max_num_batched_tokens is not None
            else self.config.max_num_batched_tokens
        )
        seq_budget = int(
            max_num_seqs if max_num_seqs is not None else self.config.max_num_seqs
        )
        if token_budget <= 0 or seq_budget <= 0:
            self._last_batch = ScheduleBatch()
            return self._last_batch

        scheduled: list[ScheduledRequest] = []
        self._scheduled_now = set()

        def add_step(state: RequestState, query_len: int, is_prefill: bool) -> None:
            nonlocal token_budget, seq_budget
            query_len = min(int(query_len), token_budget)
            if query_len <= 0:
                return
            scheduled.append(
                ScheduledRequest(
                    request_id=state.request_id,
                    query_start=state.computed_tokens,
                    num_query_tokens=query_len,
                    is_prefill=is_prefill,
                    status=state.status,
                    priority=state.priority,
                )
            )
            self._scheduled_now.add(state.request_id)
            state.status = (
                RequestStatus.PREFILLING if is_prefill else RequestStatus.DECODING
            )
            token_budget -= query_len
            seq_budget -= 1

        active = [
            state
            for state in self._requests.values()
            if not state.finished
            and state.status
            in (
                RequestStatus.RUNNING,
                RequestStatus.PREFILLING,
                RequestStatus.DECODING,
            )
        ]

        # Decodes first: they are cheap and preserve high generation throughput.
        for state in active:
            if token_budget <= 0 or seq_budget <= 0:
                break
            if state.status == RequestStatus.WAITING:
                continue
            if state.is_prefill or not state.needs_decode:
                continue
            self._ensure_cache_request(state)
            if not self._check_capacity(
                state, state.sequence_length + 1, allow_preempt=False
            ):
                self.preempt(state.request_id)
                continue
            add_step(state, 1, is_prefill=False)

        # Chunked prefill already running.
        for state in active:
            if token_budget <= 0 or seq_budget <= 0:
                break
            if (
                state.status == RequestStatus.WAITING
                or state.request_id in self._scheduled_now
                or not state.is_prefill
            ):
                continue
            chunk_limit = (
                self.config.prefill_chunk_size
                if self.config.prefill_chunk_size is not None
                else token_budget
            )
            query_len = min(
                state.sequence_length - state.computed_tokens,
                token_budget,
                chunk_limit,
            )
            self._ensure_cache_request(state)
            if not self._check_capacity(
                state, state.computed_tokens + query_len, allow_preempt=True
            ):
                self.preempt(state.request_id)
                continue
            add_step(state, query_len, is_prefill=True)

        # Admit new requests from the waiting queue.
        while self._waiting and token_budget > 0 and seq_budget > 0:
            request_id = self._waiting[0]
            state = self._requests[request_id]
            if state.finished:
                self._waiting.popleft()
                continue
            if state.status in (
                RequestStatus.PREFILLING,
                RequestStatus.DECODING,
                RequestStatus.RUNNING,
            ):
                self._waiting.popleft()
                continue

            if state.is_prefill:
                chunk_limit = (
                    self.config.prefill_chunk_size
                    if self.config.prefill_chunk_size is not None
                    else token_budget
                )
                query_len = min(
                    state.sequence_length - state.computed_tokens,
                    token_budget,
                    chunk_limit,
                )
                is_prefill = True
            elif state.needs_decode:
                query_len = 1
                is_prefill = False
            else:
                self.finish_request(request_id)
                self._waiting.popleft()
                continue

            self._ensure_cache_request(state)
            if not self._check_capacity(
                state, state.computed_tokens + query_len, allow_preempt=True
            ):
                break
            self._waiting.popleft()
            state.status = RequestStatus.RUNNING
            add_step(state, query_len, is_prefill)

        self._last_batch = ScheduleBatch(scheduled)
        self._total_scheduled_tokens += self._last_batch.num_scheduled_tokens
        return self._last_batch

    def advance(self, batch: Optional[ScheduleBatch] = None) -> None:
        """Commit the token counts from the most recently executed batch."""

        executed = self._last_batch if batch is None else batch
        if executed is None:
            return
        for step in executed.requests:
            state = self._requests.get(step.request_id)
            if state is None or state.finished:
                continue
            if step.is_prefill:
                state.computed_tokens += step.num_query_tokens
                state.status = (
                    RequestStatus.PREFILLING
                    if state.is_prefill
                    else RequestStatus.DECODING
                )
                if not state.needs_decode and not state.is_prefill:
                    self.finish_request(step.request_id)
            else:
                state.computed_tokens += step.num_query_tokens
                state.generated_tokens += step.num_query_tokens
                if state.generated_tokens >= state.max_new_tokens:
                    self.finish_request(step.request_id)
                else:
                    state.status = RequestStatus.DECODING

    step_complete = advance
    complete_step = advance
    step = advance

    def finish_request(self, request_id: Hashable) -> None:
        state = self._requests.get(request_id)
        if state is None:
            return
        state.status = RequestStatus.FINISHED
        state.computed_tokens = state.sequence_length
        if self.cache is not None:
            self.cache.release(request_id, missing_ok=True)
        try:
            self._waiting.remove(request_id)
        except ValueError:
            pass

    finish = finish_request

    def abort_request(self, request_id: Hashable) -> None:
        state = self._requests.pop(request_id, None)
        if state is None:
            return
        if self.cache is not None:
            self.cache.release(request_id, missing_ok=True)
        try:
            self._waiting.remove(request_id)
        except ValueError:
            pass

    abort = abort_request
    remove_request = abort_request

    def release_all(self) -> None:
        self._requests.clear()
        self._waiting.clear()
        self._last_batch = ScheduleBatch()
        if self.cache is not None:
            self.cache.release_all()

    reset = release_all
    clear = release_all

    def get_request(self, request_id: Hashable) -> RequestState:
        return self._requests[request_id]

    def __len__(self) -> int:
        return self.num_requests


RequestScheduler = PagedScheduler
BlockScheduler = PagedScheduler
PagedAttentionScheduler = PagedScheduler
MixedBatchScheduler = PagedScheduler
Scheduler = PagedScheduler

