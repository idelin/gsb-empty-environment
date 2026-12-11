# Packed distributed bidirectional RNN

CPU-only PyTorch module for variable-length speech/event sequences. It accepts
packed sequences, ragged sequence lists, or padded tensors plus lengths, and
keeps the recurrent work packed throughout forward and backward.

## Why this avoids the usual bugs

- Zero-length samples are removed before entering the recurrent kernel.
  Padded positions never contribute to a gate, a hidden state, or a gradient.
- Lengths are sorted internally, but all outputs and final states are written
  back in the caller's original sample order.
- Returned `PackedSequence` metadata includes zero-length samples, so shards can
  be concatenated or reordered without losing an index.
- Memory is proportional to the total number of effective time steps, not
  `batch_size * max_sequence_length`.
- The recurrent work is one packed CPU kernel per layer/shard, not one Python
  RNN call per sample.

## API

```python
import torch
from packed_birnn import PackedBiGRU, PackedBiLSTM, unpack_packed_sequence

model = PackedBiGRU(input_size=16, hidden_size=32, num_layers=2)

# 1. Ragged list. This is the lowest-memory input form.
sequences = [torch.randn(length, 16) for length in (7, 0, 1, 4)]
packed, h_n = model(sequences)
rows = unpack_packed_sequence(packed)
# rows[i].shape == (length_i, 2 * hidden_size)

# 2. Padded tensor plus lengths. Only the valid prefixes are packed.
padded = torch.randn(4, 7, 16)
lengths = torch.tensor([7, 0, 1, 4])
packed, h_n = model(padded, lengths)

# 3. LSTM results use the standard nested state form.
lstm = PackedBiLSTM(input_size=16, hidden_size=32)
packed, (h_n, c_n) = lstm(padded, lengths)
```

`h_n` has shape `(num_layers * 2, batch, hidden_size)` and is ordered by the
input sample index. GRU/LSTM outputs are packed in descending-length order and
carry `sorted_indices`/`unsorted_indices`; use `unpack_packed_sequence` when a
list is more convenient than `torch.nn.utils.rnn.pad_packed_sequence`. For
batches containing zero-length rows, prefer `unpack_packed_sequence`: PyTorch's
padded helper assumes every packed batch row contributes at least one time step.

## Distributed shards

```python
shards = [
    {"input": seq_a, "lengths": len_a, "sample_ids": ids_a},
    {"input": seq_b, "lengths": len_b, "sample_ids": ids_b},
]

result = model.forward_shards(shards)
for sample_id, sequence in result.sequence_outputs():
    ...

# Global final state, indexed by sample ID.
result.h_n
```

Calling one model instance for every shard is equivalent to distributed data
parallel training: every call shares the same parameters, and normal PyTorch
autograd sums the local parameter gradients. `forward_shards` is only a
convenience layer; it does not change that autograd behaviour.

## Edge cases

- Empty shard: `[]`, a `(0, T, D)` tensor, or an empty `PackedSequence`.
- All zero-length samples: valid empty packed data plus zero/initial final
  states, with explicit zero parameter gradients available from the state
  loss.
- Single-step sequences: length-1 samples go through the same packed kernel and
  get finite forward/backward values.
- Zero-length rows in a mixed batch use the supplied initial state; with no
  initial state they are zero.

All arithmetic uses CPU PyTorch tensors and standard `nn.GRU`/`nn.LSTM`
parameters. There is no NumPy, CUDA, or dense padded-batch dependency.
