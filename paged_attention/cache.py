"""Reference-counted paged KV cache with copy-on-write branches."""

from __future__ import annotations

from dataclasses import dataclass, field
from typing import Hashable, Optional, Sequence

import torch


class PagedCacheError(RuntimeError):
    """Base class for cache invariant failures."""


class PagedCacheOutOfMemory(PagedCacheError):
    """Raised when no physical page can be allocated."""


OutOfMemoryError = PagedCacheOutOfMemory
CacheOutOfMemoryError = PagedCacheOutOfMemory


@dataclass
class PagedKVCacheConfig:
    num_blocks: int
    page_size: int = 16
    num_heads: int = 1
    head_dim: int = 1
    dtype: torch.dtype = torch.float32
    device: Optional[str] = None
    zero_on_free: bool = True


@dataclass
class _RequestMeta:
    block_table: list[int] = field(default_factory=list)
    num_tokens: int = 0


class PagedKVCache:
    """A fixed-capacity paged KV cache.

    Physical pages are stored as ``[num_blocks, page_size, heads, head_dim]``.
    Each logical request owns a page table.  Blocks may be shared between
    requests; the last partial page is copied before any branch writes into it.
    """

    def __init__(
        self,
        num_blocks: Optional[int] = None,
        page_size: int = 16,
        num_heads: int = 1,
        head_dim: int = 1,
        *,
        num_pages: Optional[int] = None,
        capacity: Optional[int] = None,
        n_blocks: Optional[int] = None,
        max_blocks: Optional[int] = None,
        max_pages: Optional[int] = None,
        block_size: Optional[int] = None,
        dtype: torch.dtype = torch.float32,
        device: Optional[torch.device | str] = None,
        zero_on_free: bool = True,
        config: Optional[PagedKVCacheConfig] = None,
    ) -> None:
        if config is not None:
            num_blocks = config.num_blocks
            page_size = config.page_size
            num_heads = config.num_heads
            head_dim = config.head_dim
            dtype = config.dtype
            device = config.device if device is None else device
            zero_on_free = config.zero_on_free
        if capacity is not None:
            if num_blocks is not None and int(num_blocks) != int(capacity):
                raise ValueError("num_blocks and capacity disagree")
            num_blocks = capacity
        if n_blocks is not None:
            if num_blocks is not None and int(num_blocks) != int(n_blocks):
                raise ValueError("num_blocks and n_blocks disagree")
            num_blocks = n_blocks
        if max_blocks is not None:
            if num_blocks is not None and int(num_blocks) != int(max_blocks):
                raise ValueError("num_blocks and max_blocks disagree")
            num_blocks = max_blocks
        if max_pages is not None:
            if num_blocks is not None and int(num_blocks) != int(max_pages):
                raise ValueError("num_blocks and max_pages disagree")
            num_blocks = max_pages
        if num_pages is not None:
            if num_blocks is not None and int(num_blocks) != int(num_pages):
                raise ValueError("num_blocks and num_pages disagree")
            num_blocks = num_pages
        if num_blocks is None:
            raise TypeError("num_blocks (or num_pages) is required")
        if block_size is not None:
            if int(block_size) != int(page_size) and page_size not in (None, 16):
                raise ValueError("page_size and block_size disagree")
            page_size = block_size
        if int(num_blocks) <= 0:
            raise ValueError("num_blocks must be positive")
        if int(page_size) <= 0:
            raise ValueError("page_size must be positive")
        if int(num_heads) <= 0 or int(head_dim) <= 0:
            raise ValueError("num_heads and head_dim must be positive")

        self.num_blocks = int(num_blocks)
        self.page_size = int(page_size)
        self.num_heads = int(num_heads)
        self.head_dim = int(head_dim)
        self.dtype = dtype
        self.device = torch.device(device) if device is not None else torch.device("cpu")
        self.zero_on_free = bool(zero_on_free)
        self.keys_rotated: Optional[bool] = None

        self.key_pages = torch.zeros(
            (self.num_blocks, self.page_size, self.num_heads, self.head_dim),
            dtype=self.dtype,
            device=self.device,
        )
        self.value_pages = torch.zeros_like(self.key_pages)

        self._refcounts = [0] * self.num_blocks
        self._free_blocks = list(range(self.num_blocks - 1, -1, -1))
        self._allocated_blocks = 0
        self._peak_allocated_blocks = 0
        self._requests: dict[Hashable, _RequestMeta] = {}
        self._next_request_id = 0
        self._allocation_events = 0
        self._cow_events = 0
        self._release_events = 0

    # ------------------------------------------------------------------
    # Compatibility aliases and read-only views
    # ------------------------------------------------------------------
    @property
    def block_size(self) -> int:
        return self.page_size

    @property
    def num_pages(self) -> int:
        return self.num_blocks

    @property
    def k_cache(self) -> torch.Tensor:
        return self.key_pages

    @property
    def v_cache(self) -> torch.Tensor:
        return self.value_pages

    @property
    def key_cache(self) -> torch.Tensor:
        return self.key_pages

    @property
    def value_cache(self) -> torch.Tensor:
        return self.value_pages

    @property
    def cache_k(self) -> torch.Tensor:
        return self.key_pages

    @property
    def cache_v(self) -> torch.Tensor:
        return self.value_pages

    @property
    def allocated_blocks(self) -> int:
        return self._allocated_blocks

    @property
    def num_allocated_blocks(self) -> int:
        return self._allocated_blocks

    @property
    def used_blocks(self) -> int:
        return self._allocated_blocks

    @property
    def num_used_blocks(self) -> int:
        return self._allocated_blocks

    @property
    def allocated_pages(self) -> int:
        return self._allocated_blocks

    @property
    def free_block_count(self) -> int:
        return len(self._free_blocks)

    @property
    def num_free_blocks(self) -> int:
        return len(self._free_blocks)

    @property
    def peak_allocated_blocks(self) -> int:
        return self._peak_allocated_blocks

    @property
    def peak_blocks(self) -> int:
        return self._peak_allocated_blocks

    @property
    def peak_pages(self) -> int:
        return self._peak_allocated_blocks

    @property
    def free_blocks(self) -> list[int]:
        return list(self._free_blocks)

    @property
    def refcounts(self) -> list[int]:
        return list(self._refcounts)

    @property
    def block_refcounts(self) -> list[int]:
        return list(self._refcounts)

    @property
    def num_requests(self) -> int:
        return len(self._requests)

    def has_request(self, request_id: Hashable) -> bool:
        return request_id in self._requests

    def mark_keys_rotated(self, rotated: bool = True) -> None:
        """Declare whether cached keys already contain RoPE."""

        self.keys_rotated = bool(rotated)

    @property
    def request_ids(self) -> list[Hashable]:
        return list(self._requests)

    @property
    def block_tables(self) -> dict[Hashable, list[int]]:
        return {rid: list(meta.block_table) for rid, meta in self._requests.items()}

    @property
    def request_block_tables(self) -> dict[Hashable, list[int]]:
        return self.block_tables

    @property
    def lengths(self) -> dict[Hashable, int]:
        return {rid: meta.num_tokens for rid, meta in self._requests.items()}

    @property
    def stats(self) -> dict[str, int]:
        return {
            "allocated_blocks": self._allocated_blocks,
            "free_blocks": len(self._free_blocks),
            "peak_allocated_blocks": self._peak_allocated_blocks,
            "allocation_events": self._allocation_events,
            "cow_events": self._cow_events,
            "release_events": self._release_events,
            "num_requests": len(self._requests),
        }

    def __len__(self) -> int:
        return len(self._requests)

    @property
    def capacity_pages(self) -> int:
        return self.num_blocks

    @staticmethod
    def pages_for_tokens(num_tokens: int, page_size: int) -> int:
        if num_tokens < 0:
            raise ValueError("num_tokens must be non-negative")
        if page_size <= 0:
            raise ValueError("page_size must be positive")
        return (int(num_tokens) + int(page_size) - 1) // int(page_size)

    def required_blocks(self, num_tokens: int) -> int:
        return self.pages_for_tokens(num_tokens, self.page_size)

    def _new_request_id(self) -> int:
        while self._next_request_id in self._requests:
            self._next_request_id += 1
        rid = self._next_request_id
        self._next_request_id += 1
        return rid

    def _meta(self, request_id: Hashable) -> _RequestMeta:
        try:
            return self._requests[request_id]
        except KeyError as exc:
            raise KeyError(f"unknown request_id {request_id!r}") from exc

    def _allocate_page(self) -> int:
        if not self._free_blocks:
            raise PagedCacheOutOfMemory(
                f"cache exhausted: {self._allocated_blocks}/{self.num_blocks} pages allocated"
            )
        block = self._free_blocks.pop()
        if self._refcounts[block] != 0:
            raise PagedCacheError("allocator returned a referenced block")
        self._refcounts[block] = 1
        self._allocated_blocks += 1
        self._peak_allocated_blocks = max(
            self._peak_allocated_blocks, self._allocated_blocks
        )
        self._allocation_events += 1
        return block

    def _retain_page(self, block: int) -> None:
        if not 0 <= block < self.num_blocks:
            raise PagedCacheError(f"block {block} is out of range")
        if self._refcounts[block] <= 0:
            raise PagedCacheError(f"cannot retain unallocated block {block}")
        self._refcounts[block] += 1

    def _release_page(self, block: int) -> None:
        if not 0 <= block < self.num_blocks:
            raise PagedCacheError(f"block {block} is out of range")
        if self._refcounts[block] <= 0:
            raise PagedCacheError(f"double release of block {block}")
        self._refcounts[block] -= 1
        if self._refcounts[block] == 0:
            self._allocated_blocks -= 1
            if self._allocated_blocks < 0:
                raise PagedCacheError("allocated page counter underflow")
            self._release_events += 1
            if self.zero_on_free:
                self.key_pages[block].zero_()
                self.value_pages[block].zero_()
            self._free_blocks.append(block)

    def _attach_free_page(self, block: int) -> None:
        """Attach a currently free block to a new owner."""

        if not 0 <= block < self.num_blocks:
            raise PagedCacheError(f"block {block} is out of range")
        if self._refcounts[block] != 0:
            raise PagedCacheError(f"block {block} is not free")
        try:
            self._free_blocks.remove(block)
        except ValueError as exc:
            raise PagedCacheError(f"free block {block} missing from free list") from exc
        self._refcounts[block] = 1
        self._allocated_blocks += 1
        self._peak_allocated_blocks = max(
            self._peak_allocated_blocks, self._allocated_blocks
        )
        self._allocation_events += 1

    def create_request(
        self,
        request_id: Optional[Hashable] = None,
        *,
        length: int = 0,
        request_id_or_none: Optional[Hashable] = None,
    ) -> Hashable:
        """Register a logical request.

        ``length`` reserves pages and sets the logical length without filling
        them.  Most callers leave it at zero and use :meth:`append`.
        """

        if request_id_or_none is not None:
            if request_id is not None and request_id != request_id_or_none:
                raise ValueError("request_id and request_id_or_none disagree")
            request_id = request_id_or_none
        if request_id is None:
            request_id = self._new_request_id()
        if request_id in self._requests:
            raise ValueError(f"request_id {request_id!r} already exists")
        if int(length) < 0:
            raise ValueError("length must be non-negative")
        meta = _RequestMeta()
        if length:
            pages = self.pages_for_tokens(int(length), self.page_size)
            allocated: list[int] = []
            try:
                for _ in range(pages):
                    allocated.append(self._allocate_page())
            except Exception:
                for block in allocated:
                    self._release_page(block)
                raise
            meta.block_table = allocated
            meta.num_tokens = int(length)
        self._requests[request_id] = meta
        return request_id

    add_request = create_request
    new_request = create_request

    def reserve(
        self, request_id: Hashable, num_tokens: int, available_tokens: Optional[int] = None
    ) -> int:
        """Reserve physical pages for ``num_tokens`` logical tokens.

        ``available_tokens`` is accepted for scheduler compatibility; it is a
        lower bound on the tokens covered by the reservation.
        """

        meta = self._meta(request_id)
        target = int(num_tokens)
        if available_tokens is not None:
            target = max(target, int(available_tokens))
        if target < meta.num_tokens:
            raise ValueError("cannot shrink a reservation")
        pages_needed = self.pages_for_tokens(target, self.page_size)
        missing = pages_needed - len(meta.block_table)
        if missing < 0:
            raise PagedCacheError("request has more pages than its logical length")
        new_pages: list[int] = []
        try:
            for _ in range(missing):
                new_pages.append(self._allocate_page())
        except Exception:
            for block in new_pages:
                self._release_page(block)
            raise
        meta.block_table.extend(new_pages)
        meta.num_tokens = target
        return target

    allocate = reserve
    allocate_tokens = reserve

    def _normalize_kv(
        self, key: torch.Tensor, value: torch.Tensor
    ) -> tuple[torch.Tensor, torch.Tensor]:
        if not torch.is_tensor(key) or not torch.is_tensor(value):
            raise TypeError("key and value must be torch tensors")
        if key.shape == value.shape:
            pass
        else:
            raise ValueError("key and value must have the same shape")
        if key.dim() == 4:
            if key.shape[0] != 1:
                raise ValueError("a cache append accepts one batch entry at a time")
            key = key[0]
            value = value[0]
        elif key.dim() != 3:
            raise ValueError(
                "new KV tensors must be [tokens, heads, head_dim] or [1, tokens, heads, head_dim]"
            )
        if key.shape[1] != self.num_heads or key.shape[2] != self.head_dim:
            raise ValueError(
                "KV head shape mismatch: expected "
                f"[tokens, {self.num_heads}, {self.head_dim}], got {tuple(key.shape)}"
            )
        if key.device != self.device:
            key = key.to(self.device)
            value = value.to(self.device)
        if key.dtype != self.dtype:
            key = key.to(self.dtype)
            value = value.to(self.dtype)
        return key, value

    def append(
        self,
        request_id: Hashable,
        key: torch.Tensor,
        value: torch.Tensor,
        positions: Optional[torch.Tensor] = None,
    ) -> int:
        """Append new KV rows and return the new logical sequence length.

        ``positions`` is accepted for API symmetry.  The cache stores keys as
        supplied; :class:`PagedAttention` applies RoPE before appending.
        """

        meta = self._meta(request_id)
        key, value = self._normalize_kv(key, value)
        num_new = int(key.shape[0])
        if positions is not None and int(torch.as_tensor(positions).numel()) not in (
            num_new,
            0,
        ):
            raise ValueError("positions must have the same number of entries as tokens")
        if num_new == 0:
            return meta.num_tokens

        start = meta.num_tokens
        end = start + num_new
        pages_needed = self.pages_for_tokens(end, self.page_size)
        table_len = len(meta.block_table)
        if table_len > pages_needed:
            raise PagedCacheError("block table would contain unused pages")

        extra_pages = pages_needed - table_len
        last_block_shared = (
            table_len > 0
            and start % self.page_size != 0
            and self._refcounts[meta.block_table[table_len - 1]] > 1
        )
        new_pages: list[int] = []
        cow_page: Optional[int] = None
        shared_tail_block: Optional[int] = None
        try:
            for _ in range(extra_pages):
                new_pages.append(self._allocate_page())
            if last_block_shared:
                shared_tail_block = meta.block_table[table_len - 1]
                cow_page = self._allocate_page()
                # Copy the full physical page, including bytes beyond the
                # logical prefix, before replacing the shared page.
                self.key_pages[cow_page].copy_(self.key_pages[shared_tail_block])
                self.value_pages[cow_page].copy_(
                    self.value_pages[shared_tail_block]
                )
        except Exception:
            for block in new_pages:
                self._release_page(block)
            if cow_page is not None:
                self._release_page(cow_page)
            raise

        if extra_pages:
            meta.block_table.extend(new_pages)
        if cow_page is not None:
            if shared_tail_block is None:
                raise PagedCacheError("copy-on-write tail block was lost")
            meta.block_table[table_len - 1] = cow_page
            self._cow_events += 1
            self._release_page(shared_tail_block)

        cursor = start
        source = 0
        while source < num_new:
            page_index, in_page = divmod(cursor, self.page_size)
            block = meta.block_table[page_index]
            take = min(num_new - source, self.page_size - in_page)
            self.key_pages[block, in_page : in_page + take].copy_(
                key[source : source + take]
            )
            self.value_pages[block, in_page : in_page + take].copy_(
                value[source : source + take]
            )
            source += take
            cursor += take

        meta.num_tokens = end
        return end

    append_kv = append
    extend = append
    store = append
    write_kv = append

    def append_with_positions(
        self,
        request_id: Hashable,
        key: torch.Tensor,
        value: torch.Tensor,
        positions: torch.Tensor,
    ) -> int:
        return self.append(request_id, key, value, positions=positions)

    def append_batch(
        self,
        request_ids: Sequence[Hashable],
        keys,
        values,
        positions=None,
    ) -> list[int]:
        ids = list(request_ids)
        if torch.is_tensor(keys) and keys.dim() == 4:
            key_list = [keys[i] for i in range(keys.shape[0])]
        elif isinstance(keys, (list, tuple)):
            key_list = list(keys)
        else:
            raise TypeError("keys must be [batch, tokens, heads, dim] or a list")
        if torch.is_tensor(values) and values.dim() == 4:
            value_list = [values[i] for i in range(values.shape[0])]
        elif isinstance(values, (list, tuple)):
            value_list = list(values)
        else:
            raise TypeError("values must be [batch, tokens, heads, dim] or a list")
        if len(ids) != len(key_list) or len(ids) != len(value_list):
            raise ValueError("request, key and value batch sizes disagree")
        if positions is None:
            position_list = [None] * len(ids)
        elif torch.is_tensor(positions) and positions.dim() >= 2:
            position_list = [positions[i] for i in range(len(ids))]
        elif torch.is_tensor(positions) and positions.dim() == 1:
            position_list = []
            offset = 0
            for key in key_list:
                length = int(key.shape[0])
                position_list.append(positions[offset : offset + length])
                offset += length
            if offset != int(positions.shape[0]):
                raise ValueError("positions length disagrees with key rows")
        elif isinstance(positions, (list, tuple)):
            position_list = list(positions)
        else:
            position_list = [positions] * len(ids)
        return [
            self.append(rid, key, value, positions=pos)
            for rid, key, value, pos in zip(
                ids, key_list, value_list, position_list
            )
        ]

    append_many = append_batch

    def fork(
        self,
        source_request_id: Hashable,
        prefix_len: Optional[int] = None,
        request_id: Optional[Hashable] = None,
        *,
        share_blocks: bool = True,
    ) -> Hashable:
        """Branch from a request, optionally sharing a token prefix."""

        source = self._meta(source_request_id)
        length = source.num_tokens if prefix_len is None else int(prefix_len)
        if length < 0 or length > source.num_tokens:
            raise ValueError("prefix_len must be within the source sequence")
        if request_id is None:
            request_id = self._new_request_id()
        if request_id in self._requests:
            raise ValueError(f"request_id {request_id!r} already exists")

        pages = self.pages_for_tokens(length, self.page_size)
        source_blocks = source.block_table[:pages]
        target_blocks: list[int] = []
        try:
            if share_blocks:
                for block in source_blocks:
                    self._retain_page(block)
                    target_blocks.append(block)
            else:
                for block in source_blocks:
                    new_block = self._allocate_page()
                    target_blocks.append(new_block)
                    self.key_pages[new_block].copy_(self.key_pages[block])
                    self.value_pages[new_block].copy_(self.value_pages[block])
        except Exception:
            for block in target_blocks:
                self._release_page(block)
            raise

        self._requests[request_id] = _RequestMeta(
            block_table=target_blocks, num_tokens=length
        )
        return request_id

    clone_request = fork
    branch = fork
    copy_request = fork

    def share_prefix(
        self,
        source_request_id: Hashable,
        target_request_id: Hashable,
        prefix_len: Optional[int] = None,
    ) -> None:
        """Make an empty target request share the source prefix blocks."""

        source = self._meta(source_request_id)
        target = self._meta(target_request_id)
        if target.block_table or target.num_tokens:
            raise ValueError("target request must be empty")
        length = source.num_tokens if prefix_len is None else int(prefix_len)
        if length < 0 or length > source.num_tokens:
            raise ValueError("prefix_len must be within the source sequence")
        pages = self.pages_for_tokens(length, self.page_size)
        blocks = source.block_table[:pages]
        attached: list[int] = []
        try:
            for block in blocks:
                self._retain_page(block)
                attached.append(block)
        except Exception:
            for block in attached:
                self._release_page(block)
            raise
        target.block_table = list(blocks)
        target.num_tokens = length

    def gather(
        self, request_id: Hashable, start: int = 0, end: Optional[int] = None
    ) -> tuple[torch.Tensor, torch.Tensor]:
        """Materialize a request's KV rows into contiguous logical order."""

        meta = self._meta(request_id)
        if start < 0:
            raise ValueError("start must be non-negative")
        stop = meta.num_tokens if end is None else int(end)
        if stop < start or stop > meta.num_tokens:
            raise ValueError("invalid gather range")
        if start == stop:
            empty = torch.empty(
                (0, self.num_heads, self.head_dim),
                dtype=self.dtype,
                device=self.device,
            )
            return empty, empty.clone()
        pages = self.pages_for_tokens(stop, self.page_size)
        ids = torch.as_tensor(
            meta.block_table[:pages], dtype=torch.long, device=self.device
        )
        key = self.key_pages.index_select(0, ids).reshape(
            -1, self.num_heads, self.head_dim
        )
        value = self.value_pages.index_select(0, ids).reshape(
            -1, self.num_heads, self.head_dim
        )
        return key[start:stop].clone(), value[start:stop].clone()

    get_kv = gather
    gather_kv = gather
    materialize = gather
    read = gather
    get_key_value = gather

    def gather_batch(
        self, request_ids: Sequence[Hashable]
    ) -> tuple[list[torch.Tensor], list[torch.Tensor]]:
        """Gather several requests at once when their page counts are similar."""

        ids = list(request_ids)
        metas = [self._meta(request_id) for request_id in ids]
        lengths = [meta.num_tokens for meta in metas]
        if not ids:
            return [], []
        page_counts = [
            self.pages_for_tokens(length, self.page_size) for length in lengths
        ]
        nonempty = [count for count in page_counts if count > 0]
        if (
            not nonempty
            or len(ids) == 1
            or max(nonempty) > 2 * max(1, min(nonempty))
        ):
            pairs = [self.gather(request_id) for request_id in ids]
            return [pair[0] for pair in pairs], [pair[1] for pair in pairs]

        max_pages = max(nonempty)
        tables = torch.zeros(
            (len(ids), max_pages), dtype=torch.long, device=self.device
        )
        for row, meta in enumerate(metas):
            pages = self.pages_for_tokens(meta.num_tokens, self.page_size)
            if pages:
                tables[row, :pages] = torch.as_tensor(
                    meta.block_table[:pages], dtype=torch.long, device=self.device
                )
        flat_ids = tables.reshape(-1)
        gathered_key = self.key_pages.index_select(0, flat_ids).reshape(
            len(ids), max_pages * self.page_size, self.num_heads, self.head_dim
        )
        gathered_value = self.value_pages.index_select(0, flat_ids).reshape_as(
            gathered_key
        )
        return (
            [gathered_key[i, : lengths[i]] for i in range(len(ids))],
            [gathered_value[i, : lengths[i]] for i in range(len(ids))],
        )

    gather_many = gather_batch

    def sequence_length(self, request_id: Hashable) -> int:
        return self._meta(request_id).num_tokens

    get_seq_length = sequence_length
    length = sequence_length

    def num_tokens(self, request_id: Hashable) -> int:
        return self.sequence_length(request_id)

    def block_table(self, request_id: Hashable) -> list[int]:
        return list(self._meta(request_id).block_table)

    get_block_table = block_table
    get_block_ids = block_table

    def would_fit(self, request_id: Hashable, total_tokens: int) -> bool:
        meta = self._meta(request_id)
        target = int(total_tokens)
        if target < meta.num_tokens:
            return False
        pages = self.pages_for_tokens(target, self.page_size)
        extra = pages - len(meta.block_table)
        cow = (
            len(meta.block_table) > 0
            and meta.num_tokens % self.page_size != 0
            and self._refcounts[meta.block_table[len(meta.block_table) - 1]] > 1
        )
        return extra + int(cow) <= len(self._free_blocks)

    def reorder_block_table(
        self, request_id: Hashable, new_order: Sequence[int]
    ) -> None:
        meta = self._meta(request_id)
        if len(new_order) != len(meta.block_table):
            raise ValueError("reorder must preserve the number of pages")
        if len(set(int(x) for x in new_order)) != len(new_order):
            raise ValueError("block table cannot contain duplicate pages")
        if set(int(x) for x in new_order) != set(meta.block_table):
            raise ValueError("reorder must use exactly the request's pages")
        meta.block_table = [int(x) for x in new_order]

    def set_block_table(
        self,
        request_id: Hashable,
        block_table: Sequence[int],
        *,
        length: Optional[int] = None,
    ) -> None:
        """Bind an arbitrary valid page table to a request.

        This is primarily useful for testing non-contiguous or deliberately
        shuffled page orders.  Free pages are attached; pages already owned by
        another request become shared with that request.
        """

        meta = self._meta(request_id)
        target_length = meta.num_tokens if length is None else int(length)
        if target_length < 0:
            raise ValueError("length must be non-negative")
        new_table = [int(block) for block in block_table]
        if len(set(new_table)) != len(new_table):
            raise ValueError("block table cannot contain duplicate pages")
        pages_needed = self.pages_for_tokens(target_length, self.page_size)
        if len(new_table) != pages_needed:
            raise ValueError(
                f"block table must contain exactly {pages_needed} pages for {target_length} tokens"
            )
        if any(not 0 <= block < self.num_blocks for block in new_table):
            raise ValueError("block table contains an out-of-range page")

        free_to_attach = sum(self._refcounts[block] == 0 for block in new_table)
        if free_to_attach > len(self._free_blocks):
            raise PagedCacheOutOfMemory("not enough free pages for block table")

        old_table = list(meta.block_table)
        attached: list[int] = []
        try:
            for block in new_table:
                if self._refcounts[block] == 0:
                    self._attach_free_page(block)
                else:
                    self._retain_page(block)
                attached.append(block)
        except Exception:
            for block in attached:
                self._release_page(block)
            raise

        for block in old_table:
            self._release_page(block)
        meta.block_table = new_table
        meta.num_tokens = target_length

    bind_block_table = set_block_table

    def release(self, request_id: Hashable, *, missing_ok: bool = False) -> bool:
        meta = self._requests.pop(request_id, None)
        if meta is None:
            if missing_ok:
                return False
            raise KeyError(f"unknown request_id {request_id!r}")
        for block in meta.block_table:
            self._release_page(block)
        return True

    free_request = release
    release_request = release
    remove_request = release
    delete_request = release
    abort = release
    finish = release
    free = release
    deallocate = release
    remove = release
    delete = release

    def preempt(self, request_id: Hashable, *, missing_ok: bool = False) -> bool:
        """Release all pages owned by a request that is being preempted."""
        return self.release(request_id, missing_ok=missing_ok)

    preempt_request = preempt

    def release_all(self) -> None:
        for request_id in list(self._requests):
            self.release(request_id)

    reset = release_all
    clear = release_all
    close = release_all

    def validate(self) -> bool:
        """Assert all allocator and page-table invariants."""

        table_refs = [0] * self.num_blocks
        for request_id, meta in self._requests.items():
            expected_pages = self.pages_for_tokens(meta.num_tokens, self.page_size)
            if len(meta.block_table) != expected_pages:
                raise PagedCacheError(
                    f"request {request_id!r} has {len(meta.block_table)} pages, "
                    f"expected {expected_pages}"
                )
            if len(set(meta.block_table)) != len(meta.block_table):
                raise PagedCacheError(
                    f"request {request_id!r} repeats a physical page"
                )
            for block in meta.block_table:
                table_refs[block] += 1

        if table_refs != self._refcounts:
            raise PagedCacheError("page-table references disagree with refcounts")
        referenced = sum(ref > 0 for ref in self._refcounts)
        if referenced != self._allocated_blocks:
            raise PagedCacheError("allocated page counter is inconsistent")
        if len(self._free_blocks) != self.num_blocks - self._allocated_blocks:
            raise PagedCacheError("free-list length is inconsistent")
        if any(self._refcounts[block] != 0 for block in self._free_blocks):
            raise PagedCacheError("free list contains a referenced page")
        if set(self._free_blocks) != {
            block for block, ref in enumerate(self._refcounts) if ref == 0
        }:
            raise PagedCacheError("free list does not match zero-ref pages")
        if self._allocated_blocks > self.num_blocks:
            raise PagedCacheError("allocated pages exceed cache capacity")
        if self._peak_allocated_blocks < self._allocated_blocks:
            raise PagedCacheError("peak page counter is stale")
        return True


BlockManager = PagedKVCache
BlockAllocator = PagedKVCache
PagedBlockManager = PagedKVCache
KVPageCache = PagedKVCache
KVCache = PagedKVCache
PagedCache = PagedKVCache
PagedKVCacheManager = PagedKVCache
CacheConfig = PagedKVCacheConfig

