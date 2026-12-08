"""End-to-end demonstration of the interleaved 1F1B pipeline engine (CPU).

Run:  python examples/demo.py

It sweeps several (stages P, virtual stages V, microbatches M) geometries,
including underfilled M < P bubble cases, and for each prints:
  * pipeline vs sequential loss and the maximum relative gradient error,
  * the per-rank activation-slot high-water mark vs its fixed capacity.
"""

import os
import sys

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))

import torch  # noqa: E402
import torch.nn as nn  # noqa: E402

from pipeline_interleaved.chunks import build_interleaved_chunks  # noqa: E402
from pipeline_interleaved.engine import PipelineEngine  # noqa: E402
from pipeline_interleaved.reference import (  # noqa: E402
    build_sequential,
    compare_gradients,
    relative_loss_error,
    run_sequential,
)


DIM = 8
NUM_LAYERS = 12


class Block(nn.Module):
    def __init__(self, index):
        super().__init__()
        g = torch.Generator().manual_seed(1000 + index)
        self.linear = nn.Linear(DIM, DIM)
        with torch.no_grad():
            self.linear.weight.copy_(torch.randn(DIM, DIM, generator=g))
            self.linear.bias.copy_(torch.randn(DIM, generator=g))
        self.act = nn.Tanh()

    def forward(self, x):
        return self.act(self.linear(x))


def main():
    torch.manual_seed(0)
    loss_fn = nn.MSELoss()
    geometries = [
        (1, 1, 7),
        (2, 1, 1),   # underfilled bubble
        (2, 1, 8),
        (3, 2, 2),   # M < P bubble
        (3, 2, 10),
        (4, 3, 7),
        (2, 4, 16),
    ]
    print(f"{'P':>2} {'V':>2} {'M':>3} | {'lossRelErr':>11} | {'gradRelErr':>11} | "
          f"{'slotPeak/cap':>14} | phases (warm/steady/cool)")
    for P, V, M in geometries:
        data_g = torch.Generator().manual_seed(42)
        inputs = [torch.randn(4, DIM, generator=data_g) for _ in range(M)]
        targets = [torch.randn(4, DIM, generator=data_g) for _ in range(M)]

        layers = [Block(i) for i in range(NUM_LAYERS)]
        chunks = build_interleaved_chunks(layers, P, V)
        engine = PipelineEngine(chunks, P, V, loss_fn)
        result = engine.run_step(inputs, targets)

        serial = build_sequential(lambda i: Block(i), NUM_LAYERS)
        ref_loss, ref_grads = run_sequential(serial, inputs, targets, loss_fn)
        loss_err = relative_loss_error(ref_loss, result.loss)
        grad_err = compare_gradients(ref_grads, engine.parameters())["max_rel_diff"]

        peak = max(result.peak_slots_per_rank)
        cap = result.slot_capacity_per_rank[0]
        sched = result.schedule
        print(f"{P:>2} {V:>2} {M:>3} | {loss_err:>11.2e} | {grad_err:>11.2e} | "
              f"{peak:>6}/{cap:<6} | "
              f"{sched.warmup_ops}/{sched.steady_ops}/{sched.cooldown_ops}")

        engine.commit_weights()  # legal only now that all backwards drained


if __name__ == "__main__":
    main()
