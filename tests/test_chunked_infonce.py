"""Acceptance tests for the chunked InfoNCE deliverable.

These tests compare the chunked/RemoteGrad implementation against an
independent single-machine dense baseline (``F.cross_entropy`` over the
materialized global matrix) under every partition edge case called out in
the task: uneven replicas, size-1 replicas, empty replicas, shuffled order,
same-source false-negative masks, self diagonal masking, zero norms and
extreme temperature scales.

Run:  PYTHONPATH=. pytest -q tests/test_chunked_infonce.py
"""

from __future__ import annotations

import importlib
import math
import random

import pytest
import torch
import torch.nn.functional as F

import chunked_infonce as ci
from chunked_infonce import (
    ChunkedInfoNCE,
    FalseNegativeMask,
    LogitScale,
    RemoteGrad,
    SymmetricContrastive,
    chunked_info_nce,
    chunked_infonce_remote_routes,
)

DT = torch.float64
EPS = 1e-12
RTOL_TIGHT = 1e-9
ATOL_TIGHT = 1e-10
RTOL_ACCEPT = 1e-6
ATOL_ACCEPT = 1e-8


# ---------------------------------------------------------------------------
# Independent dense single-batch baseline
# ---------------------------------------------------------------------------


def normalize_rows(x: torch.Tensor) -> torch.Tensor:
    return F.normalize(x, p=2, dim=-1, eps=EPS)


def mask_from_codes(
    a: int,
    b: int,
    *,
    self_diag: bool = False,
    q_codes=None,
    k_codes=None,
) -> torch.Tensor:
    mask = torch.zeros((a, b), dtype=torch.bool)
    if self_diag:
        n = min(a, b)
        mask[torch.arange(n), torch.arange(n)] = True
    if q_codes is not None and k_codes is not None:
        qc = torch.as_tensor(q_codes, dtype=torch.long).reshape(-1)
        kc = torch.as_tensor(k_codes, dtype=torch.long).reshape(-1)
        same = qc[:, None] == kc[None, :]
        valid = (qc[:, None] >= 0) & (kc[None, :] >= 0)
        mask = mask | (same & valid)
    return mask


def dense_from_z(
    zq: torch.Tensor,
    zk: torch.Tensor,
    scale: torch.Tensor,
    *,
    pos=None,
    mask: torch.Tensor | None = None,
    reduction: str = "mean",
) -> torch.Tensor:
    a = zq.shape[0]
    if pos is None:
        pos_t = torch.arange(a)
    else:
        pos_t = torch.as_tensor(pos, dtype=torch.long)
    logits = scale * (zq @ zk.t())
    if mask is None:
        mask = torch.zeros((a, zk.shape[0]), dtype=torch.bool)
    mask = mask.clone()
    mask[torch.arange(a), pos_t] = False
    masked = logits.masked_fill(mask, float("-inf"))
    return F.cross_entropy(masked, pos_t, reduction=reduction)


def dense_nce(
    q_raw: torch.Tensor,
    k_raw: torch.Tensor,
    scale: torch.Tensor,
    *,
    pos=None,
    self_diag: bool = False,
    q_codes=None,
    k_codes=None,
    extra_mask: torch.Tensor | None = None,
    reduction: str = "mean",
) -> torch.Tensor:
    zq = normalize_rows(q_raw)
    zk = normalize_rows(k_raw)
    mask = mask_from_codes(
        q_raw.shape[0],
        k_raw.shape[0],
        self_diag=self_diag,
        q_codes=q_codes,
        k_codes=k_codes,
    )
    if extra_mask is not None:
        mask = mask | extra_mask
    return dense_from_z(zq, zk, scale, pos=pos, mask=mask, reduction=reduction)


# ---------------------------------------------------------------------------
# Shard construction helpers
# ---------------------------------------------------------------------------


def partition_sizes(n: int, rng: random.Random, *, allow_empty: bool = True) -> list[int]:
    if n == 0:
        return [0]
    k = rng.randint(1, 5)
    cuts = sorted(rng.randint(0, n) for _ in range(k - 1))
    sizes: list[int] = []
    prev = 0
    for cut in cuts:
        sizes.append(cut - prev)
        prev = cut
    sizes.append(n - prev)
    if not allow_empty:
        sizes = [s for s in sizes if s > 0] or [n]
    return sizes


def build_shards(
    global_rows: torch.Tensor,
    sizes: list[int],
    *,
    remote: bool = False,
    codes=None,
    id_prefix: str = "r",
) -> tuple[list, list, list[int]]:
    shards: list = []
    handles: list[RemoteGrad] = []
    offsets: list[int] = []
    off = 0
    for idx, size in enumerate(sizes):
        offsets.append(off)
        tile = global_rows[off : off + size].detach().clone().to(DT)
        tile.requires_grad_(True)
        part_codes = None if codes is None else list(codes[off : off + size])
        if remote:
            handle = RemoteGrad(tile, replica_id=f"{id_prefix}{idx}", name=f"replica-{id_prefix}{idx}",
                                offset=off, source_ids=part_codes)
            shards.append(handle)
            handles.append(handle)
        else:
            shards.append(tile)
        off += size
    assert off == global_rows.shape[0]
    return shards, handles, offsets


def shard_grads(shards: list) -> list[torch.Tensor]:
    out = []
    for shard in shards:
        tensor = shard.tensor if isinstance(shard, RemoteGrad) else shard
        if tensor.shape[0] > 0:
            assert tensor.grad is not None, "shard gradient was not routed"
        out.append(tensor.grad)
    return out


def assert_grad_matches(shard_grads_list: list[torch.Tensor], ref_grad: torch.Tensor,
                        offsets: list[int], sizes: list[int], *, rtol=RTOL_TIGHT, atol=ATOL_TIGHT):
    for grad, off, size in zip(shard_grads_list, offsets, sizes):
        if size == 0:
            continue
        assert grad is not None, "non-empty shard gradient was not routed"
        expected = ref_grad[off : off + size]
        torch.testing.assert_close(grad, expected, rtol=rtol, atol=atol)


def random_rows(n: int, d: int, seed: int, *, zero_frac: float = 0.0,
                extreme: bool = False) -> torch.Tensor:
    g = torch.Generator().manual_seed(seed)
    x = torch.randn(n, d, generator=g, dtype=DT)
    if zero_frac > 0 and n > 0:
        z = torch.rand(n, generator=g) < zero_frac
        x[z] = 0.0
    if extreme:
        x = x * (10.0 ** torch.randint(-2, 7, (n, 1), generator=g).to(DT))
    return x


def random_codes(n: int, seed: int, groups: int = 4) -> list[int]:
    rng = random.Random(seed)
    return [rng.randrange(groups) for _ in range(n)]


# ---------------------------------------------------------------------------
# Core paired (one-directional) equivalence
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("chunk_size", [None, 1, 2, 3])
@pytest.mark.parametrize("scale0", [1.0, 1.0 / 0.07, 1e-3, 1e3])
@pytest.mark.parametrize(
    "sizes",
    [
        [16],
        [5, 7, 4],
        [0, 3, 0, 1, 0, 5],
        [1, 1, 1, 1, 1],
        [1, 0, 1],
        [10, 0, 0, 6],
    ],
)
def test_paired_matches_dense_all_partitions(chunk_size, scale0, sizes):
    n = sum(sizes)
    d = 6
    seed = 1000 + len(sizes) * 37 + int(abs(math.log10(scale0 + 1e-12)) * 100)
    hq = random_rows(n, d, seed, zero_frac=0.12)
    hk = random_rows(n, d, seed + 1, zero_frac=0.12)
    q_codes = random_codes(n, seed + 2, groups=3)
    k_codes = random_codes(n, seed + 3, groups=3)

    q_ref = hq.clone().requires_grad_(True)
    k_ref = hk.clone().requires_grad_(True)
    log_s_ref = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
    scale_ref = torch.exp(log_s_ref)
    mask_ref = mask_from_codes(n, n, q_codes=q_codes, k_codes=k_codes)
    loss_ref = dense_from_z(
        normalize_rows(q_ref), normalize_rows(k_ref), scale_ref, mask=mask_ref
    )
    loss_ref.backward()

    q_shards, _, q_off = build_shards(hq, sizes)
    k_shards, _, k_off = build_shards(hk, sizes)
    log_scale = LogitScale(init_scale=scale0, dtype=DT)
    mask = FalseNegativeMask(query_source=q_codes, key_source=k_codes,
                             self_diagonal=False)
    loss_ch = chunked_info_nce(
        q_shards, k_shards, logit_scale=log_scale, mask=mask,
        chunk_size=chunk_size, reduction="mean",
    )
    loss_ch.backward()

    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    torch.testing.assert_close(log_scale.log_scale.grad, log_s_ref.grad,
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    assert_grad_matches(shard_grads(q_shards), q_ref.grad, q_off, sizes)
    assert_grad_matches(shard_grads(k_shards), k_ref.grad, k_off, sizes)
    assert torch.isfinite(loss_ch)


def test_paired_source_convenience_and_remote_handles():
    sizes = [0, 4, 0, 2, 3]
    n = sum(sizes)
    d = 5
    hq = random_rows(n, d, 42, zero_frac=0.1)
    hk = random_rows(n, d, 43, zero_frac=0.1)
    codes = random_codes(n, 44, groups=3)
    scale0 = 14.2857142857

    q_ref = hq.clone().requires_grad_(True)
    k_ref = hk.clone().requires_grad_(True)
    log_s_ref = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
    loss_ref = dense_nce(q_ref, k_ref, torch.exp(log_s_ref), q_codes=codes, k_codes=codes)
    loss_ref.backward()

    q_shards, q_rgs, q_off = build_shards(hq, sizes, remote=True, codes=codes)
    k_shards, k_rgs, k_off = build_shards(hk, sizes, remote=True, codes=codes)
    log_scale = LogitScale(init_scale=scale0, dtype=DT)
    loss_ch = chunked_info_nce(
        q_shards, k_shards, logit_scale=log_scale,
        source_ids=codes, key_source_ids=codes, chunk_size=2,
    )
    loss_ch.backward()

    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    torch.testing.assert_close(log_scale.log_scale.grad, log_s_ref.grad,
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    assert_grad_matches([rg.tensor.grad for rg in q_rgs], q_ref.grad, q_off, sizes)
    assert_grad_matches([rg.tensor.grad for rg in k_rgs], k_ref.grad, k_off, sizes)


# ---------------------------------------------------------------------------
# Self-pool all-pairs with global diagonal + same-source masking
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("chunk_size", [None, 1, 2])
def test_self_pool_diagonal_and_false_negative_routing(chunk_size):
    sizes = [3, 0, 5, 1, 0, 4]
    n = sum(sizes)
    d = 7
    h = random_rows(n, d, 77, zero_frac=0.15)
    codes = random_codes(n, 78, groups=4)
    rng = random.Random(79)
    pos = [(i + 1) % n if rng.random() < 0.5 else rng.randrange(n) for i in range(n)]
    for i in range(n):
        if n > 1:
            while pos[i] == i:
                pos[i] = rng.randrange(n)
    scale0 = 2.5

    h_ref = h.clone().requires_grad_(True)
    log_s_ref = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
    mask_ref = mask_from_codes(n, n, self_diag=True, q_codes=codes, k_codes=codes)
    loss_ref = dense_from_z(
        normalize_rows(h_ref), normalize_rows(h_ref), torch.exp(log_s_ref),
        pos=pos, mask=mask_ref,
    )
    loss_ref.backward()

    shards, handles, offsets = build_shards(h, sizes, remote=True, codes=codes)
    log_scale = LogitScale(init_scale=scale0, dtype=DT)
    mask = FalseNegativeMask(query_source=codes, key_source=codes, self_diagonal=True)
    loss_ch = chunked_info_nce(
        shards, logit_scale=log_scale, mask=mask, targets=pos, chunk_size=chunk_size
    )
    loss_ch.backward()

    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    torch.testing.assert_close(log_scale.log_scale.grad, log_s_ref.grad,
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    assert_grad_matches([rg.tensor.grad for rg in handles], h_ref.grad, offsets, sizes)


def test_self_pool_default_diagonal_is_positive_matches_ce():
    sizes = [6, 0, 3]
    n = sum(sizes)
    h = random_rows(n, 4, 5)
    h_ref = h.clone().requires_grad_(True)
    log_s_ref = torch.tensor(0.0, dtype=DT, requires_grad=True)
    loss_ref = F.cross_entropy(
        torch.exp(log_s_ref) * (normalize_rows(h_ref) @ normalize_rows(h_ref).t()),
        torch.arange(n),
    )
    loss_ref.backward()

    shards, _, offsets = build_shards(h, sizes)
    log_scale = LogitScale(init_scale=1.0, dtype=DT)
    loss_ch = chunked_info_nce(shards, logit_scale=log_scale, chunk_size=2)
    loss_ch.backward()
    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    torch.testing.assert_close(log_scale.log_scale.grad, log_s_ref.grad,
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    assert_grad_matches(shard_grads(shards), h_ref.grad, offsets, sizes)


# ---------------------------------------------------------------------------
# Symmetric bidirectional
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("chunk_size", [None, 2])
def test_symmetric_matches_dense_both_directions(chunk_size):
    sizes = [4, 0, 6, 2]
    n = sum(sizes)
    d = 6
    hq = random_rows(n, d, 201, zero_frac=0.1)
    hk = random_rows(n, d, 202, zero_frac=0.1)
    cq = random_codes(n, 203, groups=3)
    ck = random_codes(n, 204, groups=3)
    scale0 = 14.2857142857

    q_ref = hq.clone().requires_grad_(True)
    k_ref = hk.clone().requires_grad_(True)
    log_s_ref = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
    scale_ref = torch.exp(log_s_ref)
    m_ab = mask_from_codes(n, n, q_codes=cq, k_codes=ck)
    m_ba = mask_from_codes(n, n, q_codes=ck, k_codes=cq)
    l_ab = dense_from_z(normalize_rows(q_ref), normalize_rows(k_ref), scale_ref, mask=m_ab)
    l_ba = dense_from_z(normalize_rows(k_ref), normalize_rows(q_ref), scale_ref, mask=m_ba)
    loss_ref = 0.5 * (l_ab + l_ba)
    loss_ref.backward()

    q_shards, q_rgs, q_off = build_shards(hq, sizes, remote=True, codes=cq)
    k_shards, k_rgs, k_off = build_shards(hk, sizes, remote=True, codes=ck)
    log_scale = LogitScale(init_scale=scale0, dtype=DT)
    sym = SymmetricContrastive(logit_scale=log_scale, chunk_size=chunk_size)
    mask = FalseNegativeMask(query_source=cq, key_source=ck, self_diagonal=False)
    loss_ch = sym(q_shards, k_shards, mask=mask)
    loss_ch.backward()

    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    torch.testing.assert_close(log_scale.log_scale.grad, log_s_ref.grad,
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    assert_grad_matches([rg.tensor.grad for rg in q_rgs], q_ref.grad, q_off, sizes)
    assert_grad_matches([rg.tensor.grad for rg in k_rgs], k_ref.grad, k_off, sizes)
    assert sym.last_peak_block_elements <= max(sizes) ** 2


# ---------------------------------------------------------------------------
# Explicit RemoteGrad route payloads (graph-free cross-process path)
# ---------------------------------------------------------------------------


def test_remote_routes_match_normalized_space_gradients():
    sizes = [0, 3, 1, 4]
    n = sum(sizes)
    d = 5
    hq = random_rows(n, d, 301, zero_frac=0.1)
    hk = random_rows(n, d, 302, zero_frac=0.1)
    cq = random_codes(n, 303, groups=3)
    ck = random_codes(n, 304, groups=3)
    scale0 = 2.0

    zq = normalize_rows(hq).detach().clone().requires_grad_(True)
    zk = normalize_rows(hk).detach().clone().requires_grad_(True)
    scale_t = torch.tensor(scale0, dtype=DT, requires_grad=True)
    mask_ab = mask_from_codes(n, n, q_codes=cq, k_codes=ck)
    loss = dense_from_z(zq, zk, scale_t, mask=mask_ab)
    gzq, gzk, gs = torch.autograd.grad(loss, [zq, zk, scale_t])

    q_rgs, _, q_off = build_shards(hq, sizes, remote=True, codes=cq, id_prefix="q")
    k_rgs, _, k_off = build_shards(hk, sizes, remote=True, codes=ck, id_prefix="k")
    loss_v, gs_route, routes = chunked_infonce_remote_routes(
        q_rgs, k_rgs, logit_scale=scale0,
        mask=FalseNegativeMask(query_source=cq, key_source=ck), chunk_size=2,
    )
    route_by_id = {r.replica_id: r.grad for r in routes}
    torch.testing.assert_close(loss_v, loss.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    torch.testing.assert_close(gs_route, gs, rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    for rg, off, size in zip(q_rgs, q_off, sizes):
        if size == 0:
            continue
        torch.testing.assert_close(route_by_id[rg.replica_id], gzq[off : off + size],
                                   rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    for rg, off, size in zip(k_rgs, k_off, sizes):
        if size == 0:
            continue
        torch.testing.assert_close(route_by_id[rg.replica_id], gzk[off : off + size],
                                   rtol=RTOL_TIGHT, atol=ATOL_TIGHT)

    target_handle = q_rgs[1]
    target_route = next(r for r in routes if r.replica_id == target_handle.replica_id)
    target_handle.receive(target_route)
    assert target_handle.grad is not None
    assert target_handle.grad.shape == (3, d)
    torch.testing.assert_close(target_handle.grad, target_route.grad,
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)


# ---------------------------------------------------------------------------
# Edge cases: zero norms, extreme scales, single samples, empty batches
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("scale0", [1e-8, 1e-3, 1.0, 1e3, 1e6])
def test_zero_norm_and_extreme_scale_are_finite_and_aligned(scale0):
    sizes = [4, 0, 3, 5]
    n = sum(sizes)
    d = 5
    h = random_rows(n, d, 401, zero_frac=0.35, extreme=True)
    codes = random_codes(n, 402, groups=3)
    pos = [((i * 7 + 3) % n) for i in range(n)]

    h_ref = h.clone().requires_grad_(True)
    log_s_ref = torch.tensor(math.log(max(scale0, 1e-300)), dtype=DT, requires_grad=True)
    mask_ref = mask_from_codes(n, n, self_diag=True, q_codes=codes, k_codes=codes)
    loss_ref = dense_from_z(
        normalize_rows(h_ref), normalize_rows(h_ref), torch.exp(log_s_ref),
        pos=pos, mask=mask_ref,
    )
    loss_ref.backward()

    shards, handles, offsets = build_shards(h, sizes, remote=True, codes=codes)
    log_scale = LogitScale(init_scale=scale0 if scale0 > 0 else 1.0, dtype=DT)
    mask = FalseNegativeMask(query_source=codes, key_source=codes, self_diagonal=True)
    loss_ch = chunked_info_nce(
        shards, logit_scale=log_scale, mask=mask, targets=pos, chunk_size=2,
    )
    loss_ch.backward()

    assert torch.isfinite(loss_ch)
    assert log_scale.log_scale.grad is not None and torch.isfinite(log_scale.log_scale.grad).all()
    for rg in handles:
        if rg.tensor.shape[0] > 0:
            assert rg.tensor.grad is not None and torch.isfinite(rg.tensor.grad).all()
    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
    assert_grad_matches([rg.tensor.grad for rg in handles], h_ref.grad, offsets, sizes,
                        rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)


def test_single_sample_replicas_and_mixed_empties():
    sizes = [0, 1, 0, 0]
    n = 1
    d = 4
    hq = random_rows(n, d, 501)
    hk = random_rows(n, d, 502)
    q_ref = hq.clone().requires_grad_(True)
    k_ref = hk.clone().requires_grad_(True)
    log_s = torch.tensor(0.0, dtype=DT, requires_grad=True)
    loss_ref = dense_nce(q_ref, k_ref, torch.exp(log_s))
    loss_ref.backward()

    q_shards, _, q_off = build_shards(hq, sizes)
    k_shards, _, k_off = build_shards(hk, sizes)
    ls = LogitScale(init_scale=1.0, dtype=DT)
    loss_ch = chunked_info_nce(q_shards, k_shards, logit_scale=ls, chunk_size=1)
    loss_ch.backward()
    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    assert_grad_matches(shard_grads(q_shards), q_ref.grad, q_off, sizes)
    assert_grad_matches(shard_grads(k_shards), k_ref.grad, k_off, sizes)


def test_all_empty_query_batch_raises():
    with pytest.raises(ValueError):
        chunked_info_nce([torch.zeros(0, 4, dtype=DT)])


@pytest.mark.parametrize("reduction", ["sum", "none"])
def test_reduction_modes(reduction):
    sizes = [5, 2, 0, 3]
    n = sum(sizes)
    d = 4
    hq = random_rows(n, d, 601)
    hk = random_rows(n, d, 602)
    q_ref = hq.clone().requires_grad_(True)
    k_ref = hk.clone().requires_grad_(True)
    scale0 = 0.8
    log_s = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
    loss_ref = dense_nce(q_ref, k_ref, torch.exp(log_s), reduction=reduction)
    loss_ref.backward() if reduction == "sum" else loss_ref.sum().backward()

    q_shards, _, q_off = build_shards(hq, sizes)
    k_shards, _, k_off = build_shards(hk, sizes)
    ls = LogitScale(init_scale=scale0, dtype=DT)
    loss_ch = chunked_info_nce(q_shards, k_shards, logit_scale=ls,
                               chunk_size=2, reduction=reduction)
    loss_ch.backward() if reduction == "sum" else loss_ch.sum().backward()
    torch.testing.assert_close(loss_ch, loss_ref.detach(), rtol=RTOL_TIGHT, atol=ATOL_TIGHT)
    assert_grad_matches(shard_grads(q_shards), q_ref.grad, q_off, sizes)
    assert_grad_matches(shard_grads(k_shards), k_ref.grad, k_off, sizes)


def test_callable_and_global_tensor_masks():
    sizes = [6, 4]
    n = 10
    d = 4
    hq = random_rows(n, d, 701)
    hk = random_rows(n, d, 702)
    codes = random_codes(n, 703, groups=2)
    global_mask = mask_from_codes(n, n, q_codes=codes, k_codes=codes)

    q_ref = hq.clone().requires_grad_(True)
    k_ref = hk.clone().requires_grad_(True)
    scale0 = 1.5
    log_s = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
    loss_ref = dense_nce(q_ref, k_ref, torch.exp(log_s), q_codes=codes, k_codes=codes)
    loss_ref.backward()

    q_shards, _, q_off = build_shards(hq, sizes)
    k_shards, _, k_off = build_shards(hk, sizes)

    ls1 = LogitScale(init_scale=scale0, dtype=DT)
    loss_tensor_mask = chunked_info_nce(q_shards, k_shards, logit_scale=ls1,
                                       mask=global_mask, chunk_size=2)
    loss_tensor_mask.backward()
    torch.testing.assert_close(loss_tensor_mask, loss_ref.detach(),
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)

    def callable_mask(q_rows, k_rows):
        qc = torch.tensor([codes[i] for i in q_rows.tolist()], dtype=torch.long)
        kc = torch.tensor([codes[j] for j in k_rows.tolist()], dtype=torch.long)
        return (qc[:, None] == kc[None, :]) & (qc[:, None] >= 0) & (kc[None, :] >= 0)

    q_shards2, _, _ = build_shards(hq, sizes)
    k_shards2, _, _ = build_shards(hk, sizes)
    ls2 = LogitScale(init_scale=scale0, dtype=DT)
    loss_call_mask = chunked_info_nce(q_shards2, k_shards2, logit_scale=ls2,
                                     mask=callable_mask, chunk_size=2)
    loss_call_mask.backward()
    torch.testing.assert_close(loss_call_mask, loss_ref.detach(),
                               rtol=RTOL_TIGHT, atol=ATOL_TIGHT)


# ---------------------------------------------------------------------------
# Memory bound + import surface
# ---------------------------------------------------------------------------


def test_peak_similarity_block_is_local_square():
    n, d = 2048, 64
    h = torch.randn(n, d, dtype=DT)
    sizes = [512, 512, 512, 512]
    shards = [h[o : o + m].clone() for o, m in zip([0, 512, 1024, 1536], sizes)]
    _, plan = chunked_info_nce(shards, return_debug=True)
    assert plan.peak_block_elements <= max(sizes) ** 2

    _, plan_chunk = chunked_info_nce(shards, chunk_size=128, return_debug=True)
    assert plan_chunk.peak_block_elements <= 128 ** 2

    uneven = [1000, 0, 37, 0, 1011]
    offs = []
    o = 0
    for m in uneven:
        offs.append(o)
        o += m
    shards_u = [h[off : off + m].clone() if m else torch.zeros(0, d, dtype=DT)
                for off, m in zip(offs, uneven)]
    _, plan_u = chunked_info_nce(shards_u, return_debug=True)
    assert plan_u.peak_block_elements <= max(uneven) ** 2


def test_alias_modules_export_contract():
    for name in ["info_nce", "infonce", "chunked_info_nce", "solution", "loss",
                 "w09_99a692091c"]:
        module = importlib.import_module(name)
        assert module.LogitScale is LogitScale
        assert module.FalseNegativeMask is FalseNegativeMask
        assert module.RemoteGrad is RemoteGrad
        assert module.SymmetricContrastive is SymmetricContrastive
        assert module.ChunkedInfoNCE is ChunkedInfoNCE


def test_module_class_api_smoke():
    n, d = 8, 4
    hq = torch.randn(n, d, dtype=DT)
    hk = torch.randn(n, d, dtype=DT)
    q_shards, _, q_off = build_shards(hq, [3, 5])
    k_shards, _, k_off = build_shards(hk, [3, 5])
    crit = ChunkedInfoNCE(LogitScale(init_scale=2.0, dtype=DT), chunk_size=2)
    loss = crit(q_shards, k_shards)
    loss.backward()
    assert crit.last_peak_block_elements <= 3 * 3
    assert q_shards[0].grad is not None and q_shards[1].grad is not None
    sym = SymmetricContrastive(LogitScale(init_scale=1.0, dtype=DT), chunk_size=2)
    loss_s = sym(q_shards, k_shards)
    loss_s.backward()
    assert torch.isfinite(loss_s)


# ---------------------------------------------------------------------------
# Broad randomized acceptance sweep with the stated 1e-6 criterion
# ---------------------------------------------------------------------------


def test_randomized_acceptance_sweep_within_1e6():
    rng = random.Random(20261209)
    for trial in range(60):
        n = rng.randint(1, 24)
        d = rng.randint(1, 8)
        sizes = partition_sizes(n, rng)
        mode = rng.choice(["paired", "self", "sym"])
        cs = rng.choice([None, 1, 2, 3])
        scale0 = rng.choice([1e-4, 1e-2, 1.0, 14.2857, 1e2, 1e4])
        seed = 10_000 + trial
        hq = random_rows(n, d, seed, zero_frac=0.1)
        hk = random_rows(n, d, seed + 1, zero_frac=0.1)
        codes = random_codes(n, seed + 2, groups=rng.randint(2, 5))

        if mode == "paired":
            q_ref = hq.clone().requires_grad_(True)
            k_ref = hk.clone().requires_grad_(True)
            log_s = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
            ref = dense_nce(q_ref, k_ref, torch.exp(log_s), q_codes=codes, k_codes=codes)
            ref.backward()
            qs, _, qo = build_shards(hq, sizes)
            ks, _, ko = build_shards(hk, sizes)
            ls = LogitScale(init_scale=scale0, dtype=DT)
            got = chunked_info_nce(
                qs, ks, logit_scale=ls,
                mask=FalseNegativeMask(codes, codes), chunk_size=cs,
            )
            got.backward()
            torch.testing.assert_close(got, ref.detach(), rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            torch.testing.assert_close(ls.log_scale.grad, log_s.grad,
                                       rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            assert_grad_matches(shard_grads(qs), q_ref.grad, qo, sizes,
                                rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            assert_grad_matches(shard_grads(ks), k_ref.grad, ko, sizes,
                                rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)

        elif mode == "self":
            h = hq
            pos = [rng.randrange(n) for _ in range(n)]
            if n > 1:
                for i in range(n):
                    while pos[i] == i:
                        pos[i] = rng.randrange(n)
            h_ref = h.clone().requires_grad_(True)
            log_s = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
            mask_ref = mask_from_codes(n, n, self_diag=True, q_codes=codes, k_codes=codes)
            ref = dense_from_z(normalize_rows(h_ref), normalize_rows(h_ref),
                               torch.exp(log_s), pos=pos, mask=mask_ref)
            ref.backward()
            shards, handles, off = build_shards(h, sizes, remote=True, codes=codes)
            ls = LogitScale(init_scale=scale0, dtype=DT)
            got = chunked_info_nce(
                shards, logit_scale=ls,
                mask=FalseNegativeMask(codes, codes, self_diagonal=True),
                targets=pos, chunk_size=cs,
            )
            got.backward()
            torch.testing.assert_close(got, ref.detach(), rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            torch.testing.assert_close(ls.log_scale.grad, log_s.grad,
                                       rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            assert_grad_matches([rg.tensor.grad for rg in handles], h_ref.grad, off, sizes,
                                rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)

        else:
            q_ref = hq.clone().requires_grad_(True)
            k_ref = hk.clone().requires_grad_(True)
            log_s = torch.tensor(math.log(scale0), dtype=DT, requires_grad=True)
            sc = torch.exp(log_s)
            m_ab = mask_from_codes(n, n, q_codes=codes, k_codes=codes)
            m_ba = mask_from_codes(n, n, q_codes=codes, k_codes=codes)
            ref = 0.5 * (
                dense_from_z(normalize_rows(q_ref), normalize_rows(k_ref), sc, mask=m_ab)
                + dense_from_z(normalize_rows(k_ref), normalize_rows(q_ref), sc, mask=m_ba)
            )
            ref.backward()
            qs, qr, qo = build_shards(hq, sizes, remote=True, codes=codes)
            ks, kr, ko = build_shards(hk, sizes, remote=True, codes=codes)
            ls = LogitScale(init_scale=scale0, dtype=DT)
            sym = SymmetricContrastive(logit_scale=ls, chunk_size=cs)
            got = sym(qs, ks, mask=FalseNegativeMask(codes, codes))
            got.backward()
            torch.testing.assert_close(got, ref.detach(), rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            torch.testing.assert_close(ls.log_scale.grad, log_s.grad,
                                       rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            assert_grad_matches([rg.tensor.grad for rg in qr], q_ref.grad, qo, sizes,
                                rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
            assert_grad_matches([rg.tensor.grad for rg in kr], k_ref.grad, ko, sizes,
                                rtol=RTOL_ACCEPT, atol=ATOL_ACCEPT)
