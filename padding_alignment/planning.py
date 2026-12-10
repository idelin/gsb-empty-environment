"""Framework-neutral padding and position alignment planning.

The planner never interprets padding slots as model tokens.  Every valid token
keeps its local causal position ``0 .. length - 1`` regardless of where it is
placed inside the padded batch tensor.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Iterable, Sequence


PADDING_SIDES = ("left", "right")


class PaddingAlignmentError(ValueError):
    """Raised when a batch cannot be represented by an alignment plan."""


def _coerce_integer_sequence(value: object) -> tuple[int, ...]:
    if hasattr(value, "tolist"):
        value = value.tolist()
    if isinstance(value, (str, bytes, bytearray)):
        raise PaddingAlignmentError("Token sequences must be integer sequences")
    try:
        return tuple(int(token) for token in value)  # type: ignore[arg-type]
    except TypeError as exc:
        raise PaddingAlignmentError("Token sequences must contain integers") from exc


def _normalize_sides(
    batch_size: int, padding_side: str | Sequence[str]
) -> tuple[str, ...]:
    if isinstance(padding_side, str):
        sides = (padding_side,) * batch_size
    else:
        sides = tuple(padding_side)
    if len(sides) != batch_size:
        raise PaddingAlignmentError(
            f"Expected one padding side per sequence ({batch_size}), got {len(sides)}"
        )
    for side in sides:
        if side not in PADDING_SIDES:
            raise PaddingAlignmentError(
                f"Unsupported padding side {side!r}; expected one of {PADDING_SIDES}"
            )
    return sides


def _is_single_integer_sequence(value: object) -> bool:
    if hasattr(value, "dim") and hasattr(value, "numel"):
        try:
            return int(value.dim()) == 1
        except Exception:
            return False
    if isinstance(value, (list, tuple)) and value:
        return all(
            isinstance(token, int) and not isinstance(token, bool)
            for token in value
        )
    return False


@dataclass(frozen=True)
class PaddingPlan:
    """Immutable alignment description for one padded prefill batch."""

    sequences: tuple[tuple[int, ...], ...]
    padded_ids: tuple[tuple[int, ...], ...]
    attention_mask: tuple[tuple[int, ...], ...]
    position_ids: tuple[tuple[int, ...], ...]
    lengths: tuple[int, ...]
    offsets: tuple[int, ...]
    padding_sides: tuple[str, ...]
    pad_token_id: int
    max_length: int
    packed_ids: tuple[int, ...]
    packed_positions: tuple[int, ...]
    segment_starts: tuple[int, ...]
    last_columns: tuple[int, ...]

    @property
    def batch_size(self) -> int:
        return len(self.sequences)

    @property
    def total_valid_tokens(self) -> int:
        return sum(self.lengths)

    def decode_positions(self, step: int = 0) -> tuple[int, ...]:
        """Positions for the next synchronized decode step.

        ``step`` is zero for the first token after prefill.  Position counting
        starts at zero for the first prompt token, so the first generated token
        uses ``length``.
        """
        return tuple(length + int(step) for length in self.lengths)

    def valid_columns(self, row: int) -> tuple[int, ...]:
        offset = self.offsets[row]
        return tuple(range(offset, offset + self.lengths[row]))


def build_padding_plan(
    sequences: Iterable[Sequence[int]],
    pad_token_id: int = 0,
    padding_side: str | Sequence[str] = "left",
) -> PaddingPlan:
    """Build aligned padded tensors, masks, local positions and packed segments.

    ``sequences`` may contain Python integer sequences or one-dimensional
    framework tensors.  A per-row padding side may be supplied, although online
    generation normally uses ``"left"`` for every row.
    """
    if _is_single_integer_sequence(sequences):
        sequences = (sequences,)
    raw_sequences = tuple(
        _coerce_integer_sequence(sequence) for sequence in sequences
    )
    if not raw_sequences:
        raise PaddingAlignmentError("At least one prompt is required")
    if any(length == 0 for length in (len(sequence) for sequence in raw_sequences)):
        raise PaddingAlignmentError("Empty prompts are not supported by this decoder path")

    sides = _normalize_sides(len(raw_sequences), padding_side)
    max_length = max(len(sequence) for sequence in raw_sequences)
    pad = int(pad_token_id)

    padded_ids: list[tuple[int, ...]] = []
    attention_mask: list[tuple[int, ...]] = []
    position_ids: list[tuple[int, ...]] = []
    lengths: list[int] = []
    offsets: list[int] = []
    last_columns: list[int] = []
    packed_ids: list[int] = []
    packed_positions: list[int] = []
    segment_starts: list[int] = []

    cursor = 0
    for sequence, side in zip(raw_sequences, sides):
        length = len(sequence)
        offset = max_length - length if side == "left" else 0
        right_padding = max_length - length - offset

        padded_row = (
            (pad,) * offset
            + sequence
            + (pad,) * right_padding
        )
        mask_row = (
            (0,) * offset
            + (1,) * length
            + (0,) * right_padding
        )
        position_row = (
            (0,) * offset
            + tuple(range(length))
            + (0,) * right_padding
        )

        padded_ids.append(padded_row)
        attention_mask.append(mask_row)
        position_ids.append(position_row)
        lengths.append(length)
        offsets.append(offset)
        last_columns.append(offset + length - 1)
        segment_starts.append(cursor)
        packed_ids.extend(sequence)
        packed_positions.extend(range(length))
        cursor += length

    return PaddingPlan(
        sequences=raw_sequences,
        padded_ids=tuple(padded_ids),
        attention_mask=tuple(attention_mask),
        position_ids=tuple(position_ids),
        lengths=tuple(lengths),
        offsets=tuple(offsets),
        padding_sides=sides,
        pad_token_id=pad,
        max_length=max_length,
        packed_ids=tuple(packed_ids),
        packed_positions=tuple(packed_positions),
        segment_starts=tuple(segment_starts),
        last_columns=tuple(last_columns),
    )


def plan_from_padded_batch(
    input_ids: object,
    attention_mask: object | None = None,
    pad_token_id: int | None = None,
    padding_side: str | Sequence[str] = "left",
) -> PaddingPlan:
    """Repair an already merged padded batch.

    Valid token IDs are recovered through ``attention_mask`` and their order is
    preserved.  The returned plan replaces any shifted position IDs with the
    correct per-sample local positions.
    """
    if hasattr(input_ids, "tolist"):
        input_ids = input_ids.tolist()
    if not isinstance(input_ids, Sequence) or isinstance(input_ids, (str, bytes)):
        raise PaddingAlignmentError("input_ids must be a [batch, length] sequence")

    padded_rows = tuple(_coerce_integer_sequence(row) for row in input_ids)
    if not padded_rows:
        raise PaddingAlignmentError("input_ids batch is empty")
    width = len(padded_rows[0])
    if any(len(row) != width for row in padded_rows):
        raise PaddingAlignmentError("input_ids rows must have the same length")

    if attention_mask is None:
        if pad_token_id is None:
            raise PaddingAlignmentError(
                "attention_mask is required when pad_token_id is not provided"
            )
        mask_rows = tuple(
            tuple(1 if token != pad_token_id else 0 for token in row)
            for row in padded_rows
        )
    else:
        if hasattr(attention_mask, "tolist"):
            attention_mask = attention_mask.tolist()
        mask_rows = tuple(_coerce_integer_sequence(row) for row in attention_mask)
        if any(len(row) != width for row in mask_rows):
            raise PaddingAlignmentError("attention_mask shape must match input_ids")

    sequences = tuple(
        tuple(token for token, valid in zip(row, mask_row) if valid)
        for row, mask_row in zip(padded_rows, mask_rows)
    )
    inferred_pad = pad_token_id if pad_token_id is not None else 0
    return build_padding_plan(sequences, inferred_pad, padding_side)


def decode_position_ids(lengths: Sequence[int], step: int = 0) -> tuple[int, ...]:
    """Return correct local positions for a synchronized decode step."""
    return tuple(int(length) + int(step) for length in lengths)
