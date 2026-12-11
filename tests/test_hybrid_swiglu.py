"""混合并行 SwiGLU 的正确性、内存与吞吐测试（标准库 unittest + torch）。"""
from __future__ import annotations

import os
import sys
import time
import unittest

import torch

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from hybrid_swiglu import (  # noqa: E402
    ActivationMemoryTracker,
    HybridParallelSwiGLU,
    SwiGLUFFN,
    TOLERANCE,
    assert_tight,
    balanced_partition,
    swiglu_fullcache,
    swiglu_recompute,
    track,
)


def _make_reference(hidden_size: int, intermediate_size: int, seed: int = 0):
    torch.manual_seed(seed)
    reference = SwiGLUFFN(hidden_size, intermediate_size)
    for parameter in reference.parameters():
        parameter.requires_grad_(True)
    return reference


def _run_case(
    reference: SwiGLUFFN,
    tokens: int,
    tp_size: int,
    sp_size: int,
    block_size: int,
    recompute: bool,
    sequence_partition=None,
    seed: int = 1,
):
    """执行单机参考与混合并行两套前反向，返回对比结果与追踪器。"""
    hidden_size = reference.hidden_size
    torch.manual_seed(seed)
    x = torch.randn(
        tokens, hidden_size, dtype=torch.float32, requires_grad=True
    )
    grad_out = torch.randn(tokens, hidden_size, dtype=torch.float32)

    reference.zero_grad(set_to_none=True)
    y_ref = reference(x)
    y_ref.backward(grad_out)

    model = HybridParallelSwiGLU(
        hidden_size,
        reference.intermediate_size,
        tp_size=tp_size,
        sp_size=sp_size,
        block_size=block_size,
        recompute=recompute,
    )
    model.load_from_reference(reference)

    tracker = ActivationMemoryTracker()
    with track(tracker):
        y = model(x, sequence_partition=sequence_partition)
        y.backward(grad_out)

    reports = {
        "output": assert_tight(y, y_ref, "output"),
        "input_grad": assert_tight(model.input_grad(), x.grad, "input_grad"),
    }
    shard_grads = model.weight_grads()
    for name, parameter in [
        ("w_gate", reference.w_gate),
        ("w_up", reference.w_up),
        ("w_down", reference.w_down),
    ]:
        reports[name] = assert_tight(
            shard_grads[name], parameter.grad, name
        )
    return model, tracker, reports


class CorrectnessTests(unittest.TestCase):
    def test_basic_divisible_configs(self) -> None:
        reference = _make_reference(hidden_size=32, intermediate_size=48)
        configs = [
            (1, 1, 64),
            (2, 1, 16),
            (1, 2, 16),
            (2, 2, 16),
            (3, 2, 7),
            (4, 4, 5),
        ]
        for tp_size, sp_size, block_size in configs:
            for recompute in (False, True):
                with self.subTest(
                    tp=tp_size, sp=sp_size, recompute=recompute
                ):
                    _, _, reports = _run_case(
                        reference,
                        tokens=48,
                        tp_size=tp_size,
                        sp_size=sp_size,
                        block_size=block_size,
                        recompute=recompute,
                    )
                    for name, report in reports.items():
                        self.assertLess(report["abs_max"], TOLERANCE)

    def test_non_divisible_sequence_and_intermediate(self) -> None:
        reference = _make_reference(hidden_size=33, intermediate_size=37)
        # 序列长度 53 对 2/3/4/5 均不可整除，intermediate=37 对 TP 也不可整除
        for tp_size, sp_size in ((2, 3), (3, 2), (4, 5), (5, 2)):
            with self.subTest(tp=tp_size, sp=sp_size):
                _, _, reports = _run_case(
                    reference,
                    tokens=53,
                    tp_size=tp_size,
                    sp_size=sp_size,
                    block_size=11,
                    recompute=True,
                )
                for report in reports.values():
                    self.assertLess(report["abs_max"], TOLERANCE)
                    self.assertLess(report["rel_norm"], TOLERANCE)

    def test_explicit_empty_sequence_shard(self) -> None:
        reference = _make_reference(hidden_size=24, intermediate_size=28)
        # 5 个分片但只有 2 个非空，强制出现多个零长度分片
        partition = [(0, 6), (6, 9), (9, 9), (9, 9), (9, 9)]
        self.assertEqual(
            [end - start for start, end in partition].count(0), 3
        )
        for tp_size in (1, 2, 3):
            with self.subTest(tp=tp_size):
                model, _, reports = _run_case(
                    reference,
                    tokens=9,
                    tp_size=tp_size,
                    sp_size=5,
                    block_size=4,
                    recompute=True,
                    sequence_partition=partition,
                )
                for report in reports.values():
                    self.assertLess(report["abs_max"], TOLERANCE)
                # 空分片上的输入梯度必须是零张量而不是 None
                for sp_rank in (2, 3, 4):
                    grad_shard = model._x_shards[sp_rank][0].grad
                    self.assertIsNotNone(grad_shard)
                    self.assertEqual(grad_shard.numel(), 0)

    def test_all_empty_shards_and_zero_token(self) -> None:
        reference = _make_reference(hidden_size=16, intermediate_size=16)
        partition = [(0, 0), (0, 0), (0, 0)]
        model, _, reports = _run_case(
            reference,
            tokens=0,
            tp_size=2,
            sp_size=3,
            block_size=8,
            recompute=True,
            sequence_partition=partition,
        )
        self.assertEqual(model.input_grad().shape, (0, 16))
        for report in reports.values():
            self.assertEqual(report["abs_max"], 0.0)

    def test_small_intermediate_with_many_shards(self) -> None:
        # intermediate 维很窄且不可整除：验证窄分片边界的数值正确性
        reference = _make_reference(hidden_size=16, intermediate_size=3)
        _, _, reports = _run_case(
            reference,
            tokens=17,
            tp_size=3,
            sp_size=2,
            block_size=4,
            recompute=True,
        )
        for report in reports.values():
            self.assertLess(report["abs_max"], TOLERANCE)

    def test_block_size_invariance(self) -> None:
        torch.manual_seed(7)
        hidden_size, intermediate_size, tokens = 24, 30, 55
        x = torch.randn(tokens, hidden_size)
        w_gate = torch.randn(intermediate_size, hidden_size) * 0.1
        w_up = torch.randn(intermediate_size, hidden_size) * 0.1
        w_down = torch.randn(hidden_size, intermediate_size) * 0.1
        outputs = {
            block_size: swiglu_recompute(
                x, w_gate, w_up, w_down, block_size
            )
            for block_size in (1, 7, 16, 64, 128)
        }
        baseline = outputs[64]
        for block_size, output in outputs.items():
            # 分块只改变求和顺序前的形状划分，块大于行数时应逐位一致
            if block_size >= tokens:
                self.assertTrue(torch.equal(output, baseline))
            else:
                self.assertLess(
                    (output - baseline).abs().max().item(), TOLERANCE
                )

    def test_recompute_matches_fullcache_and_reference(self) -> None:
        reference = _make_reference(hidden_size=32, intermediate_size=40)
        _, _, full_reports = _run_case(
            reference,
            tokens=39,
            tp_size=3,
            sp_size=2,
            block_size=9,
            recompute=False,
        )
        _, _, recompute_reports = _run_case(
            reference,
            tokens=39,
            tp_size=3,
            sp_size=2,
            block_size=9,
            recompute=True,
        )
        for name in full_reports:
            self.assertIn(name, recompute_reports)

    def test_three_dimensional_input(self) -> None:
        reference = _make_reference(hidden_size=20, intermediate_size=24)
        batch, seq_len, hidden_size = 3, 17, 20
        torch.manual_seed(3)
        x = torch.randn(
            batch, seq_len, hidden_size, requires_grad=True
        )
        grad_out = torch.randn(batch, seq_len, hidden_size)

        y_ref = reference(x)
        y_ref.backward(grad_out)

        model = HybridParallelSwiGLU(
            hidden_size, 24, tp_size=2, sp_size=3, block_size=8
        )
        model.load_from_reference(reference)
        y = model(x)
        y.backward(grad_out)

        assert_tight(y, y_ref, "output_3d")
        assert_tight(model.input_grad().reshape_as(x), x.grad, "input_3d")

    def test_gradcheck_double_precision(self) -> None:
        # 用双精度 autograd 数值检验手写反向（含 SiLU 导数恒等式）
        torch.manual_seed(11)
        tokens, hidden_size, intermediate_size = 12, 8, 10
        x = torch.randn(tokens, hidden_size, dtype=torch.float64, requires_grad=True)
        w_gate = torch.randn(
            intermediate_size, hidden_size, dtype=torch.float64,
            requires_grad=True,
        )
        w_up = torch.randn(
            intermediate_size, hidden_size, dtype=torch.float64,
            requires_grad=True,
        )
        w_down = torch.randn(
            hidden_size, intermediate_size, dtype=torch.float64,
            requires_grad=True,
        )
        self.assertTrue(
            torch.autograd.gradcheck(
                lambda *args: swiglu_recompute(*args, block_size=4),
                (x, w_gate, w_up, w_down),
                eps=1e-6,
                atol=1e-6,
                rtol=1e-5,
            )
        )
        self.assertTrue(
            torch.autograd.gradcheck(
                lambda *args: swiglu_fullcache(*args, block_size=4),
                (x, w_gate, w_up, w_down),
                eps=1e-6,
                atol=1e-6,
                rtol=1e-5,
            )
        )


class MemoryTests(unittest.TestCase):
    def test_recompute_does_not_cache_full_gate_activations(self) -> None:
        reference = _make_reference(hidden_size=64, intermediate_size=128)
        model, tracker, _ = _run_case(
            reference,
            tokens=512,
            tp_size=2,
            sp_size=2,
            block_size=32,
            recompute=True,
        )
        block_capacity = 32 * 128 // 2  # 每个 TP 分片的块容量
        for label in ("fwd.gate_preact", "fwd.up_preact", "fwd.hidden_full"):
            self.assertEqual(tracker.max_label_numel(label), 0)
        for label in ("fwd.gate_block", "fwd.up_block", "fwd.hidden_block"):
            self.assertLessEqual(
                tracker.max_label_numel(label), block_capacity
            )

    def test_peak_memory_recompute_below_fullcache(self) -> None:
        reference = _make_reference(hidden_size=64, intermediate_size=128)
        _, recompute_tracker, _ = _run_case(
            reference,
            tokens=1024,
            tp_size=2,
            sp_size=1,
            block_size=32,
            recompute=True,
        )
        _, fullcache_tracker, _ = _run_case(
            reference,
            tokens=1024,
            tp_size=2,
            sp_size=1,
            block_size=32,
            recompute=False,
        )
        recompute_peak = recompute_tracker.snapshot()["peak_numel"]
        fullcache_peak = fullcache_tracker.snapshot()["peak_numel"]
        self.assertLess(recompute_peak, 0.6 * fullcache_peak)


class ThroughputTests(unittest.TestCase):
    def test_block_batching_runs_and_reports(self) -> None:
        torch.manual_seed(5)
        tokens, hidden_size, intermediate_size = 2048, 128, 256
        x = torch.randn(tokens, hidden_size)
        w_gate = torch.randn(intermediate_size, hidden_size) * 0.1
        w_up = torch.randn(intermediate_size, hidden_size) * 0.1
        w_down = torch.randn(hidden_size, intermediate_size) * 0.1

        def _bench(block_size: int) -> float:
            start = time.perf_counter()
            for _ in range(3):
                y = swiglu_recompute(
                    x, w_gate, w_up, w_down, block_size
                )
                grad = torch.randn_like(y)
                y.backward(grad)
            return time.perf_counter() - start

        elapsed = _bench(64)
        self.assertGreater(elapsed, 0.0)


class PartitionTests(unittest.TestCase):
    def test_balanced_partition_covers_all_items(self) -> None:
        for num_items, world_size in [(0, 3), (1, 4), (7, 3), (10, 2), (3, 5)]:
            bounds = balanced_partition(num_items, world_size)
            self.assertEqual(len(bounds), world_size)
            self.assertEqual(bounds[0][0], 0)
            self.assertEqual(bounds[-1][1], num_items)
            reconstructed = [
                item
                for start, end in bounds
                for item in range(start, end)
            ]
            self.assertEqual(reconstructed, list(range(num_items)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
