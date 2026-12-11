"""CPU PyTorch utilities for sharded, variable-length bidirectional RNNs.

The implementation deliberately keeps every recurrent operation in packed form.
Zero-length samples are removed before the recurrent kernel is entered, results
are written back by sample index, and padded regions never participate in the
forward or backward pass.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, Dict, Iterable, Iterator, List, Mapping, Optional, Sequence, Tuple, Union

import torch
from torch import Tensor, nn
from torch.nn.utils.rnn import PackedSequence

__all__ = [
    "PackedBiRNN",
    "PackedBiDirectionalRNN",
    "PackedRNN",
    "PackedBiGRU",
    "PackedBiLSTM",
    "DistributedPackedBiRNN",
    "DistributedPackedRNN",
    "DistributedPackedBiGRU",
    "DistributedPackedBiLSTM",
    "DistributedBiRNN",
    "BiGRU",
    "BiLSTM",
    "PackedShard",
    "DistributedOutput",
    "unpack_packed_sequence",
    "packed_sequence_lengths",
]


def _length_list(lengths: Any, expected: Optional[int] = None) -> List[int]:
    if isinstance(lengths, Tensor):
        values = lengths.detach().to(device="cpu", dtype=torch.long).reshape(-1).tolist()
    else:
        values = list(lengths)

    result = [int(value) for value in values]
    if expected is not None and len(result) != expected:
        raise ValueError(
            f"lengths must contain one entry per sample ({expected}), got {len(result)}"
        )
    if any(value < 0 for value in result):
        raise ValueError("sequence lengths must be non-negative")
    return result


def packed_sequence_lengths(
    batch_sizes: Tensor, batch_size: Optional[int] = None
) -> Tensor:
    """Return per-row sequence lengths for a descending packed batch.

    ``batch_sizes[t]`` is the number of rows alive at time ``t``.  Consequently
    row ``j`` has length ``sum(batch_sizes > j)``.  ``batch_size`` may be
    supplied to recover trailing zero-length rows whose metadata is stored on
    the ``PackedSequence`` rather than in ``batch_sizes``.
    """

    batch_sizes = batch_sizes.detach().to(device="cpu", dtype=torch.long).reshape(-1)
    if batch_size is None:
        batch = int(batch_sizes[0]) if batch_sizes.numel() else 0
    else:
        batch = int(batch_size)
    if batch == 0:
        return torch.empty(0, dtype=torch.long)
    if batch_sizes.numel() == 0:
        return torch.zeros(batch, dtype=torch.long)
    # batch_sizes is non-increasing.  Binary-search the reversed (ascending)
    # vector instead of materializing a timesteps x batch comparison matrix.
    ascending = batch_sizes.flip(0)
    rows = torch.arange(batch, dtype=torch.long)
    return batch_sizes.numel() - torch.searchsorted(ascending, rows, right=True)


def _metadata_batch_size(packed: PackedSequence) -> int:
    if packed.sorted_indices is not None:
        return int(packed.sorted_indices.numel())
    if packed.batch_sizes.numel() == 0:
        return 0
    return int(packed.batch_sizes[0].item())


def _unpack_packed(packed: PackedSequence) -> List[Tensor]:
    """Unpack a PackedSequence without materializing a padded batch."""

    batch = _metadata_batch_size(packed)
    if batch == 0:
        return []

    row_lengths = packed_sequence_lengths(packed.batch_sizes, batch_size=batch)
    if row_lengths.numel() != batch:
        if batch == 0:
            row_lengths = torch.empty(0, dtype=torch.long)
        elif int(packed.batch_sizes.numel()) == 0 or int(packed.batch_sizes.max().item()) == 0:
            row_lengths = torch.zeros(batch, dtype=torch.long)
        else:
            raise ValueError("batch_sizes and sorted_indices describe different batch sizes")
    starts = torch.cumsum(row_lengths, dim=0) - row_lengths
    rows: List[Tensor] = []
    for start, length in zip(starts.tolist(), row_lengths.tolist()):
        rows.append(packed.data[int(start) : int(start + length)])

    sorted_indices = packed.sorted_indices
    if sorted_indices is None:
        return rows

    # sorted_indices maps a row in packed data order to its original batch index.
    ordered: List[Optional[Tensor]] = [None] * batch
    for packed_row, original_index in enumerate(
        sorted_indices.detach().to(device="cpu", dtype=torch.long).tolist()
    ):
        ordered[int(original_index)] = rows[packed_row]
    if any(row is None for row in ordered):
        raise ValueError("PackedSequence metadata does not cover the whole batch")
    return [row for row in ordered if row is not None]


def unpack_packed_sequence(packed: PackedSequence) -> List[Tensor]:
    """Return one ``(length_i, feature)`` tensor per original sample.

    Unlike :func:`torch.nn.utils.rnn.pad_packed_sequence`, this never creates a
    dense ``batch x max_length`` tensor.
    """

    return _unpack_packed(packed)


class PackedBiRNN(nn.Module):
    """A bidirectional GRU/LSTM that consumes and emits packed sequences.

    Parameters
    ----------
    input_size:
        Number of features at each time step.
    hidden_size:
        Number of hidden units per direction and layer.
    num_layers:
        Number of recurrent layers.
    rnn_type:
        ``"GRU"`` or ``"LSTM"`` (case-insensitive).
    batch_first:
        Layout used when a dense tensor plus ``lengths`` is supplied.  Packed
        inputs and sequence lists do not depend on this flag.

    Notes
    -----
    * Padding is never fed to the recurrent kernel.  Zero-length samples are
      filtered out and their final state is the supplied initial state.
    * The returned :class:`~torch.nn.utils.rnn.PackedSequence` carries full
      ``sorted_indices``/``unsorted_indices`` metadata, including zero-length
      samples.  Use :func:`unpack_packed_sequence` to recover the original
      order without padding.
    * Hidden-state tensors use the input batch order, not the internal
      length-sorted order.  This makes shard aggregation an index operation.
    """

    def __init__(
        self,
        input_size: int,
        hidden_size: int,
        num_layers: Union[int, str] = 1,
        rnn_type: str = "GRU",
        bias: bool = True,
        batch_first: bool = True,
        dropout: float = 0.0,
        bidirectional: bool = True,
        device: Any = None,
        dtype: Any = None,
        **kwargs: Any,
    ) -> None:
        super().__init__()

        # Be forgiving to callers that pass the recurrent type as the third
        # positional argument.
        if isinstance(num_layers, str):
            rnn_type = num_layers
            num_layers = 1

        kind = "GRU" if str(rnn_type).upper().startswith("GRU") else None
        if kind is None and str(rnn_type).upper().startswith("LSTM"):
            kind = "LSTM"
        if kind is None:
            raise ValueError("rnn_type must be 'GRU' or 'LSTM'")

        if int(num_layers) < 1:
            raise ValueError("num_layers must be at least 1")
        if int(hidden_size) < 1 or int(input_size) < 1:
            raise ValueError("input_size and hidden_size must be positive")

        factory_kwargs: Dict[str, Any] = {}
        if device is not None:
            factory_kwargs["device"] = device
        if dtype is not None:
            factory_kwargs["dtype"] = dtype

        allowed = {"proj_size": kwargs["proj_size"]} if ("proj_size" in kwargs and kind == "GRU") else {}
        if allowed:
            proj_size = int(allowed["proj_size"])
            if proj_size < 0:
                raise ValueError("proj_size must be non-negative")
            if proj_size > 0:
                factory_kwargs["proj_size"] = proj_size

        unknown = set(kwargs) - {"proj_size"}
        if unknown:
            names = ", ".join(sorted(unknown))
            raise TypeError(f"unexpected keyword argument(s): {names}")

        rnn_class = nn.GRU if kind == "GRU" else nn.LSTM
        self.rnn: Union[nn.GRU, nn.LSTM] = rnn_class(
            input_size=int(input_size),
            hidden_size=int(hidden_size),
            num_layers=int(num_layers),
            bias=bool(bias),
            batch_first=True,
            dropout=float(dropout),
            bidirectional=bool(bidirectional),
            **factory_kwargs,
        )

        self.rnn_type = kind
        self.input_size = int(input_size)
        self.hidden_size = int(hidden_size)
        self.num_layers = int(num_layers)
        self.bidirectional = bool(bidirectional)
        self.batch_first = bool(batch_first)
        self.num_directions = 2 if self.bidirectional else 1
        self.proj_size = int(getattr(self.rnn, "proj_size", 0) or 0)
        self.output_size = self.proj_size if self.proj_size > 0 else self.hidden_size

    # A small compatibility shim: callers used to nn.RNNBase can read the
    # standard parameter names directly from this wrapper as well.
    def __getattr__(self, name: str) -> Any:
        modules = object.__getattribute__(self, "__dict__").get("_modules", {})
        rnn = modules.get("rnn")
        if rnn is not None and hasattr(rnn, name):
            return getattr(rnn, name)
        raise AttributeError(name)

    def flatten_parameters(self) -> None:
        self.rnn.flatten_parameters()

    # ------------------------------------------------------------------
    # Input normalization
    # ------------------------------------------------------------------

    def _prepare_sequences(
        self,
        inputs: Any,
        lengths: Any,
        batch_first: Optional[bool],
    ) -> Tuple[List[Tensor], List[int]]:
        if isinstance(inputs, PackedSequence):
            rows = _unpack_packed(inputs)
            return rows, [int(row.shape[0]) for row in rows]

        if torch.is_tensor(inputs):
            if inputs.dim() == 2:
                row = inputs
                if row.shape[-1] != self.input_size:
                    raise ValueError(
                        f"expected input_size={self.input_size}, got {row.shape[-1]}"
                    )
                if row.shape[0] == 0 and lengths is not None:
                    empty_lengths = _length_list(lengths)
                    if len(empty_lengths) == 0:
                        return [], []
                row_lengths = [int(row.shape[0])] if lengths is None else _length_list(lengths, 1)
                if row_lengths[0] > row.shape[0]:
                    raise ValueError("length exceeds the available number of time steps")
                return [row[: row_lengths[0]]], row_lengths

            if inputs.dim() != 3:
                raise ValueError("input tensor must be 2-D (T, D) or 3-D (N, T, D)")

            if inputs.shape[-1] != self.input_size:
                raise ValueError(
                    f"expected input_size={self.input_size}, got {inputs.shape[-1]}"
                )

            use_batch_first = self.batch_first if batch_first is None else bool(batch_first)
            prepared_lengths = _length_list(lengths) if lengths is not None else None
            if prepared_lengths is not None:
                requested_batch = len(prepared_lengths)
                if inputs.shape[0] == requested_batch and inputs.shape[1] != requested_batch:
                    use_batch_first = True
                elif inputs.shape[1] == requested_batch and inputs.shape[0] != requested_batch:
                    use_batch_first = False
            if use_batch_first:
                batch, timesteps = int(inputs.shape[0]), int(inputs.shape[1])
            else:
                timesteps, batch = int(inputs.shape[0]), int(inputs.shape[1])

            if prepared_lengths is None:
                row_lengths = [timesteps] * batch
            else:
                if len(prepared_lengths) != batch:
                    raise ValueError(
                        f"lengths must contain one entry per sample ({batch}), "
                        f"got {len(prepared_lengths)}"
                    )
                row_lengths = prepared_lengths

            if any(length > timesteps for length in row_lengths):
                raise ValueError("a sequence length exceeds the padded sequence dimension")

            if use_batch_first:
                rows = [inputs[index, : row_lengths[index], :] for index in range(batch)]
            else:
                rows = [inputs[: row_lengths[index], index, :] for index in range(batch)]
            return rows, row_lengths

        if isinstance(inputs, (list, tuple)):
            rows = []
            for item in inputs:
                if not torch.is_tensor(item):
                    raise TypeError("each sequence must be a torch.Tensor")
                if item.dim() == 1:
                    if self.input_size != 1:
                        raise ValueError("1-D sequence is only valid when input_size == 1")
                    item = item.unsqueeze(-1)
                if item.dim() != 2 or item.shape[-1] != self.input_size:
                    raise ValueError(
                        f"each sequence must have shape (T, {self.input_size})"
                    )
                rows.append(item)

            if lengths is None:
                row_lengths = [int(row.shape[0]) for row in rows]
            else:
                row_lengths = _length_list(lengths, len(rows))
            for row, length in zip(rows, row_lengths):
                if length > row.shape[0]:
                    raise ValueError("length exceeds the available number of time steps")
            rows = [row[:length] for row, length in zip(rows, row_lengths)]
            return rows, row_lengths

        raise TypeError("input must be a Tensor, a sequence list, or a PackedSequence")

    def _empty_input(self, rows: Sequence[Tensor]) -> Tensor:
        if rows:
            return rows[0].new_empty((0, self.input_size))
        parameter = next(self.rnn.parameters())
        return parameter.new_empty((0, self.input_size))

    def _parameter_zero(self, reference: Tensor) -> Tensor:
        """A differentiable scalar zero touching every parameter.

        It is used only for zero-length rows so that a batch containing no
        recurrent work still produces explicit zero parameter gradients instead
        of silently leaving them as ``None``.
        """

        total: Optional[Tensor] = None
        for parameter in self.rnn.parameters():
            term = parameter.sum()
            total = term if total is None else total + term
        if total is None:
            return reference.new_zeros(())
        return total * 0.0

    def _initial_state(
        self,
        hx: Any,
        batch: int,
        dtype: torch.dtype,
        device: torch.device,
    ) -> Tuple[Tensor, Optional[Tensor]]:
        state_shape = (self.num_layers * self.num_directions, batch, self.hidden_size)
        if hx is None:
            zero = torch.zeros(state_shape, dtype=dtype, device=device)
            return zero, zero.clone() if self.rnn_type == "LSTM" else None

        if self.rnn_type == "LSTM":
            if not isinstance(hx, (tuple, list)) or len(hx) != 2:
                raise ValueError("LSTM hx must be a (h_0, c_0) tuple")
            h_0, c_0 = hx
            h_0 = torch.as_tensor(h_0, dtype=dtype, device=device)
            c_0 = torch.as_tensor(c_0, dtype=dtype, device=device)
            if tuple(h_0.shape) != state_shape or tuple(c_0.shape) != state_shape:
                raise ValueError(
                    f"LSTM initial states must have shape {state_shape}, "
                    f"got {tuple(h_0.shape)} and {tuple(c_0.shape)}"
                )
            return h_0, c_0

        h_0 = torch.as_tensor(hx, dtype=dtype, device=device)
        if tuple(h_0.shape) != state_shape:
            raise ValueError(f"initial hidden state must have shape {state_shape}")
        return h_0, None

    def _packed_batch_sizes(self, lengths: Sequence[int]) -> Tensor:
        max_length = max(lengths, default=0)
        if max_length == 0:
            return torch.empty(0, dtype=torch.long)
        length_tensor = torch.tensor(lengths, dtype=torch.long)
        histogram = torch.bincount(length_tensor, minlength=max_length + 1)
        survivors = histogram.flip(0).cumsum(0).flip(0)
        return survivors[1:]

    def _make_packed_output(
        self,
        data: Tensor,
        lengths: Sequence[int],
        permutation: Sequence[int],
        anchor: Optional[Tensor],
    ) -> PackedSequence:
        batch = len(lengths)
        batch_sizes = self._packed_batch_sizes(lengths)

        if batch == 0:
            sorted_indices = None
            unsorted_indices = None
        else:
            sorted_indices = torch.tensor(permutation, dtype=torch.long, device=data.device)
            unsorted_indices = torch.argsort(sorted_indices)

        if anchor is not None:
            data = data + anchor
        return PackedSequence(
            data=data,
            batch_sizes=batch_sizes,
            sorted_indices=sorted_indices,
            unsorted_indices=unsorted_indices,
        )

    # ------------------------------------------------------------------
    # Packed recurrence
    # ------------------------------------------------------------------

    def _forward_sequences(
        self,
        rows: Sequence[Tensor],
        lengths: Sequence[int],
        hx: Any,
    ) -> Union[
        Tuple[PackedSequence, Tensor],
        Tuple[PackedSequence, Tuple[Tensor, Tensor]],
    ]:
        batch = len(rows)
        if len(lengths) != batch:
            raise ValueError("the number of lengths must match the batch size")
        if any(length < 0 for length in lengths):
            raise ValueError("sequence lengths must be non-negative")

        # The first N entries are the non-empty sequences, sorted descending.
        permutation = sorted(range(batch), key=lambda index: (-lengths[index], index))
        active = sum(1 for length in lengths if length > 0)

        data = self._empty_input(rows)
        if data.dim() != 2 or data.shape[-1] != self.input_size:
            raise ValueError(
                f"packed data must have shape (total_steps, {self.input_size})"
            )

        if active:
            data = torch.cat([rows[index] for index in permutation[:active]], dim=0)

        dtype = data.dtype
        device = data.device
        initial_h, initial_c = self._initial_state(hx, batch, dtype, device)

        out_features = self.num_directions * self.output_size
        empty_out = data.new_empty((0, out_features))
        full_h = initial_h.clone()
        full_c = initial_c.clone() if initial_c is not None else None
        working_h: Optional[Tensor] = None
        working_c: Optional[Tensor] = None

        if active:
            active_rows = permutation[:active]
            active_h = initial_h[:, active_rows, :].contiguous()
            active_c = (
                initial_c[:, active_rows, :].contiguous()
                if initial_c is not None
                else None
            )
            packed_input = PackedSequence(
                data=data,
                batch_sizes=self._packed_batch_sizes(lengths),
                sorted_indices=None,
                unsorted_indices=None,
            )

            if self.rnn_type == "GRU":
                out_data, working_h = self.rnn(packed_input, active_h)
            else:
                out_data, (working_h, working_c) = self.rnn(
                    packed_input, (active_h, active_c)
                )

            for packed_index, original_index in enumerate(active_rows):
                full_h[:, original_index, :] = working_h[:, packed_index, :]
                if full_c is not None and working_c is not None:
                    full_c[:, original_index, :] = working_c[:, packed_index, :]
        else:
            out_data = empty_out

        needs_zero_grad_path = active < batch or batch == 0
        anchor = self._parameter_zero(full_h) if needs_zero_grad_path else None
        if needs_zero_grad_path:
            full_h = full_h + anchor
            if full_c is not None:
                full_c = full_c + anchor

        packed_output = self._make_packed_output(
            data=out_data,
            lengths=lengths,
            permutation=permutation,
            anchor=anchor if active == 0 else None,
        )

        if self.rnn_type == "LSTM":
            assert full_c is not None
            return packed_output, (full_h, full_c)
        return packed_output, full_h

    def forward(
        self,
        inputs: Any = None,
        lengths: Any = None,
        hx: Any = None,
        *,
        input: Any = None,
        seq_lengths: Any = None,
        batch_first: Optional[bool] = None,
    ) -> Union[
        Tuple[PackedSequence, Tensor],
        Tuple[PackedSequence, Tuple[Tensor, Tensor]],
    ]:
        """Run a packed, variable-length bidirectional recurrence.

        ``inputs`` can be:

        * a :class:`PackedSequence`,
        * a list/tuple of ``(length_i, input_size)`` tensors,
        * a 3-D padded tensor plus ``lengths``.

        The forward result is ``(packed_output, h_n)`` for GRU and
        ``(packed_output, (h_n, c_n))`` for LSTM.  Hidden/cell states are in
        the original sample order.
        """

        if inputs is None:
            if input is None:
                raise TypeError("forward() requires an input tensor or sequence list")
            inputs = input
        elif input is not None:
            raise TypeError("pass either 'inputs' or 'input', not both")
        if seq_lengths is not None:
            if lengths is not None:
                raise TypeError("pass either 'lengths' or 'seq_lengths', not both")
            lengths = seq_lengths

        rows, row_lengths = self._prepare_sequences(inputs, lengths, batch_first)
        return self._forward_sequences(rows, row_lengths, hx)

    # ------------------------------------------------------------------
    # Distributed helpers
    # ------------------------------------------------------------------

    def forward_shards(
        self,
        shards: Iterable[Union[Any, "PackedShard", Mapping[str, Any], Tuple[Any, ...]]],
        hx: Any = None,
        *,
        batch_first: Optional[bool] = None,
    ) -> "DistributedOutput":
        """Run one call per shard and reassemble final states by global ID.

        Each shard may be a :class:`PackedShard`, a mapping with keys
        ``input``/``x``, ``lengths``, ``sample_ids`` and optional ``hx``, or a
        tuple ``(input, lengths[, sample_ids])``.  A bare tensor or
        ``PackedSequence`` is also accepted.

        The returned :class:`DistributedOutput` keeps sequence outputs packed
        per shard and exposes final states in global sample-ID order.  Running
        all shard forwards on the same module means ordinary autograd sums the
        parameter gradients exactly as a single packed batch would.
        """

        parsed: List[PackedShard] = [_coerce_shard(shard) for shard in shards]
        if not parsed:
            dtype = next(self.rnn.parameters()).dtype
            device = next(self.rnn.parameters()).device
            dirs = self.num_layers * self.num_directions
            h_empty = torch.empty((dirs, 0, self.hidden_size), dtype=dtype, device=device)
            c_empty = h_empty.clone() if self.rnn_type == "LSTM" else None
            anchor = self._parameter_zero(h_empty)
            h_empty = h_empty + anchor
            if c_empty is not None:
                c_empty = c_empty + anchor
            return DistributedOutput(
                outputs=[],
                h_n=h_empty,
                c_n=c_empty,
                sample_ids=[],
                shard_sizes=[],
            )

        prepared: List[Tuple[PackedShard, List[Tensor], List[int], List[int]]] = []
        next_id = 0
        for shard in parsed:
            rows, row_lengths = self._prepare_sequences(
                shard.input,
                shard.lengths,
                shard.batch_first if shard.batch_first is not None else batch_first,
            )
            if shard.sample_ids is None:
                ids = list(range(next_id, next_id + len(rows)))
            else:
                id_values = shard.sample_ids
                if isinstance(id_values, Tensor):
                    ids = id_values.detach().to(device="cpu", dtype=torch.long).reshape(-1).tolist()
                else:
                    ids = [int(value) for value in id_values]
                if len(ids) != len(rows):
                    raise ValueError("sample_ids must contain one ID per sequence")
            if any(global_id < 0 for global_id in ids):
                raise ValueError("sample_ids must be non-negative")
            next_id = max(next_id, max(ids, default=-1) + 1)
            prepared.append((shard, rows, row_lengths, ids))

        all_ids = [global_id for _, _, _, ids in prepared for global_id in ids]
        if len(set(all_ids)) != len(all_ids):
            raise ValueError("sample_ids must be unique across shards")
        global_batch = max(all_ids, default=-1) + 1
        if all_ids and set(all_ids) != set(range(global_batch)):
            # Sparse IDs are legal; the state tensor still uses max(ID)+1 rows.
            pass

        first_row = next(
            (rows[0] for _, rows, _, _ in prepared if rows),
            None,
        )
        if first_row is not None:
            dtype = first_row.dtype
            device = first_row.device
        else:
            parameter = next(self.rnn.parameters())
            dtype = parameter.dtype
            device = parameter.device
        dirs = self.num_layers * self.num_directions
        h_global = torch.zeros(
            (dirs, global_batch, self.hidden_size), dtype=dtype, device=device
        )
        c_global = (
            torch.zeros_like(h_global) if self.rnn_type == "LSTM" else None
        )
        if global_batch == 0:
            anchor = self._parameter_zero(h_global)
            h_global = h_global + anchor
            if c_global is not None:
                c_global = c_global + anchor

        outputs: List[PackedSequence] = []
        local_states: List[Tuple[int, ...]] = []
        for shard, rows, row_lengths, ids in prepared:
            local_hx = shard.hx
            if local_hx is None and hx is not None:
                id_tensor = torch.tensor(ids, dtype=torch.long, device=h_global.device)
                if self.rnn_type == "LSTM":
                    local_hx = (
                        hx[0][:, id_tensor, :],
                        hx[1][:, id_tensor, :],
                    )
                else:
                    local_hx = hx[:, id_tensor, :]

            output, state = self._forward_sequences(rows, row_lengths, local_hx)
            outputs.append(output)
            if self.rnn_type == "LSTM":
                local_h, local_c = state
                id_tensor = torch.tensor(ids, dtype=torch.long, device=local_h.device)
                h_global[:, id_tensor, :] = local_h
                if c_global is not None:
                    c_global[:, id_tensor, :] = local_c
            else:
                local_h = state
                id_tensor = torch.tensor(ids, dtype=torch.long, device=local_h.device)
                h_global[:, id_tensor, :] = local_h
            local_states.append(tuple(ids))

        return DistributedOutput(
            outputs=outputs,
            h_n=h_global,
            c_n=c_global,
            sample_ids=local_states,
            shard_sizes=[len(rows) for _, rows, _, _ in prepared],
        )


class PackedBiGRU(PackedBiRNN):
    """Convenience class for a packed bidirectional GRU."""

    def __init__(
        self,
        input_size: int,
        hidden_size: int,
        num_layers: int = 1,
        bias: bool = True,
        batch_first: bool = True,
        dropout: float = 0.0,
        bidirectional: bool = True,
        device: Any = None,
        dtype: Any = None,
        **kwargs: Any,
    ) -> None:
        super().__init__(
            input_size=input_size,
            hidden_size=hidden_size,
            num_layers=num_layers,
            rnn_type="GRU",
            bias=bias,
            batch_first=batch_first,
            dropout=dropout,
            bidirectional=bidirectional,
            device=device,
            dtype=dtype,
            **kwargs,
        )


class PackedBiLSTM(PackedBiRNN):
    """Convenience class for a packed bidirectional LSTM."""

    def __init__(
        self,
        input_size: int,
        hidden_size: int,
        num_layers: int = 1,
        bias: bool = True,
        batch_first: bool = True,
        dropout: float = 0.0,
        bidirectional: bool = True,
        device: Any = None,
        dtype: Any = None,
        **kwargs: Any,
    ) -> None:
        super().__init__(
            input_size=input_size,
            hidden_size=hidden_size,
            num_layers=num_layers,
            rnn_type="LSTM",
            bias=bias,
            batch_first=batch_first,
            dropout=dropout,
            bidirectional=bidirectional,
            device=device,
            dtype=dtype,
            **kwargs,
        )


class DistributedPackedBiRNN(PackedBiRNN):
    """Alias emphasizing the shard-aware entry point."""


class DistributedPackedBiGRU(PackedBiGRU):
    """Shard-aware bidirectional GRU."""


class DistributedPackedBiLSTM(PackedBiLSTM):
    """Shard-aware bidirectional LSTM."""


@dataclass
class PackedShard:
    """A shard accepted by :meth:`PackedBiRNN.forward_shards`."""

    input: Any
    lengths: Any = None
    sample_ids: Any = None
    hx: Any = None
    batch_first: Optional[bool] = None


@dataclass
class DistributedOutput:
    """Packed outputs and reconstructed global final states."""

    outputs: List[PackedSequence]
    h_n: Tensor
    c_n: Optional[Tensor]
    sample_ids: List[Tuple[int, ...]]
    shard_sizes: List[int]

    def __iter__(self) -> Iterator[Any]:
        if self.c_n is None:
            return iter((self.outputs, self.h_n))
        return iter((self.outputs, (self.h_n, self.c_n)))

    def sequence_outputs(self) -> Iterator[Tuple[int, Tensor]]:
        """Yield ``(global_id, (length_i, features))`` in shard order."""

        for packed, ids in zip(self.outputs, self.sample_ids):
            rows = unpack_packed_sequence(packed)
            for global_id, row in zip(ids, rows):
                yield int(global_id), row

    def final_hidden(self, sample_id: int) -> Tensor:
        return self.h_n[:, int(sample_id), :]

    def final_cell(self, sample_id: int) -> Tensor:
        if self.c_n is None:
            raise AttributeError("GRU results do not have a cell state")
        return self.c_n[:, int(sample_id), :]


def _coerce_shard(shard: Any) -> PackedShard:
    if isinstance(shard, PackedShard):
        return shard
    if isinstance(shard, Mapping):
        if "input" in shard:
            inputs = shard["input"]
        elif "x" in shard:
            inputs = shard["x"]
        else:
            raise ValueError("a shard mapping must contain 'input' or 'x'")
        return PackedShard(
            input=inputs,
            lengths=shard.get("lengths"),
            sample_ids=shard.get("sample_ids", shard.get("indices")),
            hx=shard.get("hx"),
            batch_first=shard.get("batch_first"),
        )
    if isinstance(shard, tuple):
        if len(shard) == 2:
            return PackedShard(input=shard[0], lengths=shard[1])
        if len(shard) == 3:
            return PackedShard(input=shard[0], lengths=shard[1], sample_ids=shard[2])
        raise ValueError("a shard tuple must be (input, lengths[, sample_ids])")
    return PackedShard(input=shard)


# Common short spellings.
PackedRNN = PackedBiRNN
PackedBiDirectionalRNN = PackedBiRNN
DistributedPackedRNN = DistributedPackedBiRNN
DistributedBiRNN = DistributedPackedBiRNN
BiGRU = PackedBiGRU
BiLSTM = PackedBiLSTM
