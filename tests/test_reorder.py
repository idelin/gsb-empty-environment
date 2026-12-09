import random

import pytest
import torch

from shadow_gsb.errors import WindowAssemblyError
from shadow_gsb.records import BadBatchSkip, MicroBatch, ReorderBuffer


def grads(value: float, shape=(2,)):
    return {"w": torch.full(shape, value, dtype=torch.float32)}


def make_record(seq: int, *, bad: bool = False, window_size: int = 4, **kwargs):
    window_id = seq // window_size
    slot = seq % window_size
    if bad:
        return MicroBatch(
            seq=seq, valid=False, sample_weight=0.0, window_id=window_id, slot=slot,
            window_slots=window_size, reason="bad", **kwargs,
        )
    return MicroBatch(
        seq=seq, gradients=grads(float(seq)), sample_weight=1.0,
        window_id=window_id, slot=slot, window_slots=window_size, **kwargs,
    )


def test_in_order_and_out_of_order_produce_same_canonical_windows():
    ordered = [make_record(seq) for seq in range(8)]
    shuffled = list(ordered)
    random.Random(1).shuffle(shuffled)

    buffer_ordered = ReorderBuffer(default_window_size=4)
    buffer_shuffled = ReorderBuffer(default_window_size=4)

    drained_ordered = []
    for record in ordered:
        buffer_ordered.add(record)
        drained_ordered.extend(buffer_ordered.drain_ready())
    drained_shuffled = []
    for record in shuffled:
        buffer_shuffled.add(record)
        drained_shuffled.extend(buffer_shuffled.drain_ready())

    assert len(drained_ordered) == 2
    assert len(drained_shuffled) == 2
    for wo, ws in zip(drained_ordered, drained_shuffled):
        assert [r.seq for r in wo] == [r.seq for r in ws]
        assert [r.slot for r in wo] == [r.slot for r in ws]


def test_window_waits_for_all_slots_then_emits_in_cursor_order():
    buffer = ReorderBuffer(default_window_size=4)
    # Deliver window 1 completely before window 0's last slot.
    for seq in (4, 5, 6, 7):
        buffer.add(make_record(seq))
        assert buffer.drain_ready() == []
    # Window 1 is complete but cursor is still window 0 -> nothing emitted.
    assert buffer.drain_ready() == []
    for seq in (0, 1, 2):
        buffer.add(make_record(seq))
        assert buffer.drain_ready() == []
    buffer.add(make_record(3))
    drained = buffer.drain_ready()
    assert len(drained) == 2
    assert [r.seq for r in drained[0]] == [0, 1, 2, 3]
    assert [r.seq for r in drained[1]] == [4, 5, 6, 7]


def test_frontier_blocks_later_windows_until_earlier_unknown_window_arrives():
    """A fully buffered later window must not jump ahead of the frontier."""
    buffer = ReorderBuffer(default_window_size=4, start_window_id=0)
    for seq in range(12, 16):  # window 3 complete, windows 0..2 unseen
        buffer.add(make_record(seq))
    assert buffer.drain_ready() == []
    assert buffer.drain_cursor == 0
    for seq in range(0, 12):  # deliver windows 0,1,2
        buffer.add(make_record(seq))
    drained = buffer.drain_ready()
    assert [[r.seq for r in window] for window in drained] == [
        [0, 1, 2, 3], [4, 5, 6, 7], [8, 9, 10, 11], [12, 13, 14, 15]
    ]


def test_bad_tombstones_close_all_bad_window():
    buffer = ReorderBuffer(default_window_size=3)
    for seq in range(3):
        buffer.add(make_record(seq, bad=True, window_size=3))
    drained = buffer.drain_ready()
    assert len(drained) == 1
    assert all(not record.valid for record in drained[0])


def test_variable_window_sizes_and_explicit_ids():
    buffer = ReorderBuffer(default_window_size=4)
    sizes = {0: 3, 1: 5}
    records = []
    seq = 0
    for window_id, size in sizes.items():
        for slot in range(size):
            records.append(
                MicroBatch(
                    seq=seq,
                    gradients=grads(float(seq)),
                    sample_weight=1.0,
                    window_id=window_id,
                    slot=slot,
                    window_slots=size,
                )
            )
            seq += 1
    random.Random(2).shuffle(records)
    for record in records:
        buffer.add(record)
    drained = buffer.drain_ready()
    assert [len(window) for window in drained] == [3, 5]
    assert [record.slot for record in drained[0]] == [0, 1, 2]
    assert [record.slot for record in drained[1]] == [0, 1, 2, 3, 4]


def test_conflicting_window_spec_rejected():
    buffer = ReorderBuffer(default_window_size=4)
    buffer.add(
        MicroBatch(seq=0, gradients=grads(1.0), window_id=0, slot=0, window_slots=4)
    )
    with pytest.raises(WindowAssemblyError):
        buffer.add(
            MicroBatch(seq=1, gradients=grads(1.0), window_id=0, slot=1, window_slots=5)
        )


def test_duplicate_sequence_ignored():
    buffer = ReorderBuffer(default_window_size=4)
    record = make_record(0)
    _, _, duplicate = buffer.add(record)
    assert duplicate is False
    _, _, duplicate = buffer.add(record)
    assert duplicate is True
    assert buffer.duplicate_count == 1
    assert buffer.accepted_count == 1


def test_buffer_state_roundtrip_preserves_pending_window():
    buffer = ReorderBuffer(default_window_size=4)
    for seq in (0, 1, 4, 5):  # partial window 0 and complete window 1 (blocked by cursor)
        buffer.add(make_record(seq))
    state = buffer.state_dict()

    restored = ReorderBuffer(default_window_size=4)
    restored.load_state_dict(state)
    assert restored.pending_window_count == 2
    assert restored.pending_record_count() == 4
    # Add the missing slots out of order and verify canonical drain.
    restored.add(make_record(2))
    restored.add(make_record(3))
    drained = restored.drain_ready()
    assert [[r.seq for r in window] for window in drained] == [[0, 1, 2, 3]]
    restored.add(make_record(6))
    restored.add(make_record(7))
    drained = restored.drain_ready()
    assert [[r.seq for r in window] for window in drained] == [[4, 5, 6, 7]]


def test_bad_batch_skip_accounting_and_tombstone():
    qc = BadBatchSkip()
    tombstone = qc.mark_skipped(seq=9, window_id=2, slot=1, reason="nan_loss")
    assert tombstone.valid is False
    assert tombstone.gradients is None
    assert qc.skipped_count == 1
    state = qc.state_dict()
    restored = BadBatchSkip()
    restored.load_state_dict(state)
    assert restored.skipped_seqs == (9,)


def test_qc_predicate_adjudicates():
    qc = BadBatchSkip(predicate=lambda batch: batch.seq % 2 == 0)
    good = MicroBatch(seq=1, gradients=grads(1.0))
    bad = MicroBatch(seq=2, gradients=grads(1.0))
    assert qc.inspect(good).valid is True
    adjudicated_bad = qc.inspect(bad)
    assert adjudicated_bad.valid is False
    assert qc.skipped_count == 1
