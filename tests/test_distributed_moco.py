from __future__ import annotations

import copy
import unittest

import torch
from torch import nn

from distributed_moco import (
    DistributedMoCo,
    InProcessReplicaGroup,
    MomentumQueue,
    average_gradients,
    distributed_info_nce_loss,
    make_replica_queues,
    update_momentum_encoder,
)


def reference_enqueue(matrix: torch.Tensor, pointer: int, keys: torch.Tensor):
    capacity = matrix.shape[0]
    result = matrix.clone()
    ptr = int(pointer)
    for row in keys:
        result[ptr].copy_(row)
        ptr = (ptr + 1) % capacity
    return result, ptr


class QueueTests(unittest.TestCase):
    def test_single_rank_variable_empty_and_oversized_batches(self):
        capacity, dim = 5, 3
        queue = MomentumQueue(capacity=capacity, dim=dim, dtype=torch.float64)
        expected = torch.zeros(capacity, dim, dtype=torch.float64)
        pointer = 0
        sizes = [0, 3, 2, 8, 0, 1, 6]
        for step, size in enumerate(sizes):
            keys = torch.arange(size * dim, dtype=torch.float64).reshape(size, dim) + step * 100
            queue.enqueue(keys)
            expected, pointer = reference_enqueue(expected, pointer, keys)
            torch.testing.assert_close(queue.queue, expected, rtol=0, atol=0)
            self.assertEqual(queue.ptr, pointer)
            self.assertEqual(queue.count, min(capacity, sum(sizes[: step + 1])))

    def test_replica_order_and_global_oversized_step(self):
        group, queues = make_replica_queues(4, 7, 2, dtype=torch.float64)
        self.assertIsInstance(group, InProcessReplicaGroup)
        sizes = [3, 0, 6, 9]
        offset = 0
        keys = []
        for size in sizes:
            keys.append(
                torch.arange(size * 2, dtype=torch.float64).reshape(size, 2) + offset
            )
            offset += 100
        for queue, local_keys in zip(queues, keys):
            queue.enqueue(local_keys)

        expected, pointer = reference_enqueue(
            torch.zeros(7, 2, dtype=torch.float64),
            0,
            torch.cat(keys, dim=0),
        )
        for queue in queues:
            torch.testing.assert_close(queue.queue, expected, rtol=0, atol=0)
            self.assertEqual(queue.ptr, pointer)
            self.assertEqual(queue.queue.numel(), 14)


class MomentumTests(unittest.TestCase):
    def test_ema_matches_reference_formula(self):
        torch.manual_seed(7)
        online = nn.Sequential(nn.Linear(4, 5), nn.LayerNorm(5))
        momentum = copy.deepcopy(online)
        before = [parameter.detach().clone() for parameter in momentum.parameters()]
        source = [parameter.detach().clone() for parameter in online.parameters()]
        update_momentum_encoder(momentum, online, momentum=0.83)
        for target, old, new in zip(momentum.parameters(), before, source):
            torch.testing.assert_close(target, 0.83 * old + 0.17 * new, rtol=1e-10, atol=1e-10)


class GlobalEquivalenceTests(unittest.TestCase):
    def _make_encoder(self, dim: int) -> nn.Module:
        torch.manual_seed(19)
        return nn.Sequential(
            nn.Linear(dim, 8),
            nn.ReLU(),
            nn.Linear(8, 3),
        ).double()

    def test_multi_round_state_and_gradients_match_single_machine(self):
        dim = 4
        world_size = 4
        capacity = 5
        base = self._make_encoder(dim)
        reference = DistributedMoCo(
            copy.deepcopy(base),
            capacity=capacity,
            feature_dim=3,
            world_size=1,
            rank=0,
            dtype=torch.float64,
            loss_reduction="sum",
        )
        group, _ = make_replica_queues(world_size, capacity, 3, dtype=torch.float64)
        replicas = [
            DistributedMoCo(
                copy.deepcopy(base),
                capacity=capacity,
                feature_dim=3,
                world_size=world_size,
                rank=rank,
                replica_group=group,
                dtype=torch.float64,
                loss_reduction="sum",
            )
            for rank in range(world_size)
        ]
        reference_optimizer = torch.optim.SGD(reference.online_encoder.parameters(), lr=0.05)
        replica_optimizers = [
            torch.optim.SGD(replica.online_encoder.parameters(), lr=0.05)
            for replica in replicas
        ]

        split_sizes = [
            [3, 0, 4, 2],
            [0, 5, 1, 0],
            [2, 2, 2, 2],
            [1, 6, 0, 4],
        ]
        generator = torch.Generator().manual_seed(123)
        for step, sizes in enumerate(split_sizes):
            total = sum(sizes)
            global_q = torch.randn(total, dim, generator=generator, dtype=torch.float64)
            global_k = torch.randn(total, dim, generator=generator, dtype=torch.float64)

            reference_optimizer.zero_grad(set_to_none=True)
            q_ref = reference.encode_online(global_q)
            k_ref = reference.encode_momentum(global_k)
            loss_ref = distributed_info_nce_loss(
                q_ref,
                k_ref,
                queue=reference.queue.queue,
                world_size=1,
                reduction="sum",
            )
            loss_ref.backward()
            reference_gradients = [
                parameter.grad.detach().clone()
                for parameter in reference.online_encoder.parameters()
                if parameter.requires_grad
            ]
            reference_optimizer.step()
            reference.after_optimizer_step(k_ref)

            offsets = []
            running = 0
            for size in sizes:
                offsets.append(running)
                running += size
            local_q = list(global_q.split(sizes, dim=0))
            local_k = list(global_k.split(sizes, dim=0))
            global_keys = torch.cat(local_k, dim=0)

            for optimizer, replica in zip(replica_optimizers, replicas):
                optimizer.zero_grad(set_to_none=True)
            for rank, replica in enumerate(replicas):
                q_local = replica.encode_online(local_q[rank])
                k_local = replica.encode_momentum(local_k[rank])
                loss_local = distributed_info_nce_loss(
                    q_local,
                    k_local,
                    queue=replica.queue.queue,
                    world_size=world_size,
                    rank=rank,
                    reduction="sum",
                    keys_global=global_keys,
                    local_offset=offsets[rank],
                )
                loss_local.backward()

            average_gradients(
                [replica.online_encoder for replica in replicas],
                average=False,
            )
            for index, parameter in enumerate(
                parameter
                for parameter in replicas[0].online_encoder.parameters()
                if parameter.requires_grad
            ):
                torch.testing.assert_close(
                    parameter.grad,
                    reference_gradients[index],
                    rtol=1e-6,
                    atol=1e-6,
                )

            for optimizer, replica in zip(replica_optimizers, replicas):
                optimizer.step()
            for rank, replica in enumerate(replicas):
                replica.after_optimizer_step(local_k[rank])

            for replica in replicas:
                for left, right in zip(
                    replica.online_encoder.parameters(),
                    reference.online_encoder.parameters(),
                ):
                    torch.testing.assert_close(left, right, rtol=1e-6, atol=1e-6)
                for left, right in zip(
                    replica.momentum_encoder.parameters(),
                    reference.momentum_encoder.parameters(),
                ):
                    torch.testing.assert_close(left, right, rtol=1e-6, atol=1e-6)
                torch.testing.assert_close(
                    replica.queue.queue,
                    reference.queue.queue,
                    rtol=1e-6,
                    atol=1e-6,
                )
                self.assertEqual(replica.queue.ptr, reference.queue.ptr)
                self.assertEqual(replica.queue.count, reference.queue.count)


if __name__ == "__main__":
    unittest.main()
