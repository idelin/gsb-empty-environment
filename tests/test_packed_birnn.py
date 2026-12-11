import copy

import pytest
import torch
from torch.nn.utils.rnn import pack_padded_sequence, pad_packed_sequence

from packed_birnn import PackedBiGRU, PackedBiLSTM, unpack_packed_sequence


def _reference(model, padded, lengths):
    packed = pack_padded_sequence(
        padded, lengths, batch_first=True, enforce_sorted=False
    )
    output, state = model(packed)
    padded_output, _ = pad_packed_sequence(output, batch_first=True)

    # nn.RNNBase already calls permute_hidden with unsorted_indices.
    return padded_output, state


@pytest.mark.parametrize("rnn_type", ["GRU", "LSTM"])
def test_forward_matches_standard_packed_kernel(rnn_type):
    torch.manual_seed(11)
    batch, time, features, hidden = 5, 9, 3, 7
    padded = torch.randn(batch, time, features)
    lengths = torch.tensor([9, 1, 0, 7, 4])

    wrapper = PackedBiGRU(features, hidden, num_layers=2)
    if rnn_type == "LSTM":
        wrapper = PackedBiLSTM(features, hidden, num_layers=2)
    reference_rnn = wrapper.rnn

    packed_out, state = wrapper(padded, lengths)
    ours_rows = unpack_packed_sequence(packed_out)

    nonzero = lengths > 0
    ref_padded, ref_state = _reference(
        reference_rnn, padded[nonzero], lengths[nonzero]
    )

    nonzero_positions = torch.nonzero(nonzero).flatten().tolist()
    for filtered_index, original_index in enumerate(nonzero_positions):
        torch.testing.assert_close(
            ours_rows[original_index],
            ref_padded[filtered_index],
            rtol=1e-5,
            atol=1e-5,
        )
    if rnn_type == "LSTM":
        ours_h, ours_c = state
        ref_h, ref_c = ref_state
        torch.testing.assert_close(
            ours_h[:, nonzero], ref_h, rtol=1e-5, atol=1e-5
        )
        torch.testing.assert_close(
            ours_c[:, nonzero], ref_c, rtol=1e-5, atol=1e-5
        )
    else:
        torch.testing.assert_close(
            state[:, nonzero], ref_state, rtol=1e-5, atol=1e-5
        )


@pytest.mark.parametrize("rnn_type", ["GRU", "LSTM"])
def test_sharded_gradients_sum_to_full_batch(rnn_type):
    torch.manual_seed(29)
    features, hidden = 4, 6
    sequences = [
        torch.randn(length, features)
        for length in (6, 1, 0, 4, 3, 1, 5)
    ]

    cls = PackedBiGRU if rnn_type == "GRU" else PackedBiLSTM
    full = cls(features, hidden, num_layers=2)
    sharded = copy.deepcopy(full)

    shuffled_order = [3, 0, 6, 2, 5, 1, 4]
    split_points = [0, 2, 4, 7]
    shards = []
    for start, end in zip(split_points, split_points[1:]):
        indices = shuffled_order[start:end]
        shards.append(
            {
                "input": [sequences[index] for index in indices],
                "sample_ids": torch.tensor(indices),
            }
        )

    def loss_from(output, state):
        loss = output.data.square().sum()
        if isinstance(state, tuple):
            loss = loss + state[0].square().sum() + state[1].square().sum()
        else:
            loss = loss + state.square().sum()
        return loss

    full_output, full_state = full(sequences)
    full_loss = loss_from(full_output, full_state)
    full_loss.backward()

    distributed = sharded.forward_shards(shards)
    shard_loss = sum(output.data.square().sum() for output in distributed.outputs)
    shard_loss = shard_loss + distributed.h_n.square().sum()
    if rnn_type == "LSTM":
        shard_loss = shard_loss + distributed.c_n.square().sum()
    shard_loss.backward()

    for (full_name, full_parameter), (shard_name, shard_parameter) in zip(
        full.named_parameters(), sharded.named_parameters()
    ):
        assert full_name == shard_name
        assert full_parameter.grad is not None
        assert shard_parameter.grad is not None
        torch.testing.assert_close(
            shard_parameter.grad, full_parameter.grad, rtol=1e-5, atol=1e-5
        )


def test_zero_length_and_single_step_edge_cases():
    torch.manual_seed(5)
    model = PackedBiGRU(3, 5)

    packed, hidden = model([])
    assert packed.data.shape == (0, 10)
    assert hidden.shape == (2, 0, 5)

    zero_rows = [torch.empty(0, 3), torch.empty(0, 3)]
    packed, hidden = model(zero_rows)
    assert packed.data.shape == (0, 10)
    assert hidden.shape == (2, 2, 5)
    assert torch.isfinite(hidden).all()
    hidden.sum().backward()
    for parameter in model.parameters():
        assert parameter.grad is not None
        assert torch.isfinite(parameter.grad).all()
        assert torch.count_nonzero(parameter.grad) == 0

    model.zero_grad(set_to_none=True)
    mixed = [torch.randn(1, 3), torch.empty(0, 3), torch.randn(7, 3)]
    packed, hidden = model(mixed)
    rows = unpack_packed_sequence(packed)
    assert rows[0].shape == (1, 10)
    assert rows[1].shape == (0, 10)
    assert rows[2].shape == (7, 10)
    assert torch.isfinite(hidden).all()


def test_unpack_preserves_original_sample_order():
    torch.manual_seed(13)
    model = PackedBiGRU(2, 4)
    rows = [torch.randn(length, 2) for length in (4, 0, 1, 3)]
    packed, _ = model(rows)

    unpacked = unpack_packed_sequence(packed)
    for original, recovered in zip(rows, unpacked):
        assert original.shape[0] == recovered.shape[0]
        assert recovered.shape[-1] == 8
