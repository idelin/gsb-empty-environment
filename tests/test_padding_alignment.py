from __future__ import annotations

import random

import pytest

torch = pytest.importorskip("torch")

from padding_alignment.planning import build_padding_plan, plan_from_padded_batch
from padding_alignment.torch_alignment import (
    AlignedInferenceHost,
    AlignedDecoderModel,
    decode_step,
    forward_batch,
    generate_batch,
    single_sequence_forward,
)


VOCAB_SIZE = 32
D_MODEL = 64
NUM_HEADS = 4
HEAD_DIM = D_MODEL // NUM_HEADS


def make_prompts(seed: int = 17, batch_size: int = 4) -> list[list[int]]:
    rng = random.Random(seed)
    lengths = [1, 512]
    for _ in range(max(0, batch_size - 2)):
        lengths.append(rng.randint(1, 512))
    prompts = []
    for length in lengths[:batch_size]:
        prompts.append([rng.randint(1, VOCAB_SIZE - 1) for _ in range(length)])
    return prompts


def make_model(dtype: torch.dtype = torch.float64) -> AlignedDecoderModel:
    torch.manual_seed(20261211)
    model = AlignedDecoderModel(
        vocab_size=VOCAB_SIZE,
        d_model=D_MODEL,
        num_layers=2,
        num_heads=NUM_HEADS,
        d_ff=128,
        max_position=1024,
        pad_token_id=0,
        eps=1e-6,
        rope_base=10000.0,
    )
    return model.to(dtype=dtype).eval()


def max_abs_difference(left: torch.Tensor, right: torch.Tensor) -> float:
    return float((left - right).abs().max().item())


def test_left_padding_uses_local_positions_for_short_sequence() -> None:
    plan = build_padding_plan([[7], list(range(512))], pad_token_id=0, side="left")

    assert plan.max_length == 512
    assert plan.padded_ids[0] == (0,) * 511 + (7,)
    assert plan.attention_mask[0] == (0,) * 511 + (1,)
    assert plan.position_ids[0] == (0,) * 511 + (0,)
    assert plan.position_ids[1] == tuple(range(512))
    assert plan.last_columns == (511, 511)
    assert plan.decode_positions() == (1, 512)


def test_right_padding_keeps_prompt_at_start() -> None:
    plan = build_padding_plan([[7, 8], [1, 2, 3, 4]], pad_token_id=0, side="right")

    assert plan.padded_ids[0] == (7, 8, 0, 0)
    assert plan.attention_mask[0] == (1, 1, 0, 0)
    assert plan.position_ids[0] == (0, 1, 0, 0)
    assert plan.position_ids[1] == (0, 1, 2, 3)
    assert plan.last_columns == (1, 3)


def test_repair_padded_batch_recovers_valid_order_and_positions() -> None:
    input_ids = torch.tensor([[0, 0, 0, 7], [1, 2, 3, 4]])
    attention_mask = torch.tensor([[0, 0, 0, 1], [1, 1, 1, 1]])

    plan = plan_from_padded_batch(
        input_ids, attention_mask, pad_token_id=0, padding_side="left"
    )

    assert plan.sequences == ((7,), (1, 2, 3, 4))
    assert plan.padded_ids[0] == (0, 0, 0, 7)
    assert plan.position_ids[0][-1] == 0
    assert plan.position_ids[1] == (0, 1, 2, 3)


def test_rope_position_ids_are_not_padded_columns() -> None:
    from padding_alignment.torch_alignment import RotaryEmbedding

    torch.manual_seed(4)
    rope = RotaryEmbedding(HEAD_DIM, max_position=64, dtype=torch.float64)
    hidden = torch.randn(2, 4, NUM_HEADS, HEAD_DIM, dtype=torch.float64)
    position_ids = torch.tensor(
        [
            [0, 0, 0, 0],
            [0, 1, 2, 3],
        ],
        dtype=torch.long,
    )

    rotated = rope(hidden, position_ids)
    short_reference = rope(hidden[0, 3:4], torch.tensor([0], dtype=torch.long))
    long_reference = rope(hidden[1], torch.arange(4, dtype=torch.long))

    assert max_abs_difference(rotated[0, 3], short_reference[0]) <= 1e-12
    assert max_abs_difference(rotated[1], long_reference) <= 1e-12


@pytest.mark.parametrize("padding_side", ["left", "right"])
@pytest.mark.parametrize("seed", [11, 29])
def test_extreme_mixed_batch_matches_unpadded_reference(
    padding_side: str, seed: int
) -> None:
    prompts = make_prompts(seed=seed, batch_size=4)
    model = make_model(torch.float64)

    with torch.no_grad():
        batch = forward_batch(
            model,
            prompts,
            padding_side=padding_side,
            use_cache=True,
            return_rope=True,
        )
        references = [
            single_sequence_forward(
                model, prompt, use_cache=False, return_rope=True
            )
            for prompt in prompts
        ]

    errors = {"final_hidden": 0.0, "layer_hidden": 0.0, "rope_q": 0.0, "rope_k": 0.0}
    for row, prompt in enumerate(prompts):
        length = len(prompt)
        start = int(batch.plan.offsets[row].item())
        valid_columns = slice(start, start + length)
        errors["final_hidden"] = max(
            errors["final_hidden"],
            max_abs_difference(
                batch.hidden_states[row, valid_columns],
                references[row].hidden_states[0],
            ),
        )
        for layer_index in range(model.num_layers):
            errors["layer_hidden"] = max(
                errors["layer_hidden"],
                max_abs_difference(
                    batch.layer_hidden_states[layer_index][row, valid_columns],
                    references[row].layer_hidden_states[layer_index][0],
                ),
            )
            errors["rope_q"] = max(
                errors["rope_q"],
                max_abs_difference(
                    batch.rope_query[layer_index][row, valid_columns],
                    references[row].rope_query[layer_index][0],
                ),
            )
            errors["rope_k"] = max(
                errors["rope_k"],
                max_abs_difference(
                    batch.rope_key[layer_index][row, valid_columns],
                    references[row].rope_key[layer_index][0],
                ),
            )

    assert batch.hidden_states.shape == (len(prompts), 512, D_MODEL)
    assert torch.isfinite(batch.hidden_states).all()
    assert max(errors.values()) <= 1e-6, errors


def test_many_leading_pads_float32_remains_finite() -> None:
    rng = random.Random(101)
    prompts = [[rng.randint(1, VOCAB_SIZE - 1)] for _ in range(7)]
    prompts.append([rng.randint(1, VOCAB_SIZE - 1) for _ in range(512)])
    model = make_model(torch.float32)

    with torch.no_grad():
        batch = forward_batch(model, prompts, padding_side="left", use_cache=False)

    assert torch.isfinite(batch.hidden_states).all()
    assert torch.isfinite(batch.logits).all()
    assert batch.next_token_ids.shape == (8,)


def test_incremental_decode_matches_serial_cache_reference() -> None:
    prompts = make_prompts(seed=77, batch_size=4)
    model = make_model(torch.float64)

    with torch.no_grad():
        batch = forward_batch(
            model, prompts, padding_side="left", use_cache=True, return_rope=True
        )
        serial_results = [
            single_sequence_forward(
                model, prompt, use_cache=True, return_rope=True
            )
            for prompt in prompts
        ]

        current_ids = batch.next_token_ids
        for step in range(3):
            batch_step = decode_step(
                model, batch, current_ids, return_rope=True
            )
            serial_steps = []
            for row, serial_result in enumerate(serial_results):
                serial_step = decode_step(
                    model,
                    serial_result,
                    [int(current_ids[row].item())],
                    return_rope=True,
                )
                serial_steps.append(serial_step)

            expected_positions = torch.tensor(
                [len(prompt) + step for prompt in prompts], dtype=torch.long
            )
            assert torch.equal(batch_step.positions, expected_positions)

            hidden_reference = torch.stack(
                [step_result.hidden_states[0] for step_result in serial_steps]
            )
            assert max_abs_difference(batch_step.hidden_states, hidden_reference) <= 1e-6

            logits_reference = torch.stack(
                [step_result.logits[0] for step_result in serial_steps]
            )
            assert max_abs_difference(batch_step.logits, logits_reference) <= 1e-6

            for layer_index in range(model.num_layers):
                query_reference = torch.stack(
                    [
                        step_result.rope_query[layer_index][0]
                        for step_result in serial_steps
                    ]
                )
                key_reference = torch.stack(
                    [
                        step_result.rope_key[layer_index][0]
                        for step_result in serial_steps
                    ]
                )
                assert (
                    max_abs_difference(
                        batch_step.rope_query[layer_index], query_reference
                    )
                    <= 1e-6
                )
                assert (
                    max_abs_difference(
                        batch_step.rope_key[layer_index], key_reference
                    )
                    <= 1e-6
                )

            current_ids = batch_step.next_token_ids

    assert batch.cache.lengths.tolist() == [len(prompt) + 3 for prompt in prompts]


def test_generate_batch_advances_every_sequence() -> None:
    prompts = make_prompts(seed=91, batch_size=2)
    model = make_model(torch.float64)

    generated, prefill, history = generate_batch(
        model, prompts, max_new_tokens=2, padding_side="left"
    )

    assert [len(tokens) for tokens in generated] == [2, 2]
    assert len(history) == 2
    assert prefill.cache.lengths.tolist() == [len(prompt) + 2 for prompt in prompts]


def test_model_call_and_host_facade() -> None:
    prompts = make_prompts(seed=123, batch_size=2)
    model = make_model(torch.float64)
    host = AlignedInferenceHost(model)

    with torch.no_grad():
        direct = model(
            prompts,
            padding_side="right",
            use_cache=False,
            return_rope=False,
            return_layer_hidden=False,
        )
        hosted = host.prefill(
            prompts,
            padding_side="left",
            use_cache=True,
            return_rope=False,
            return_layer_hidden=False,
        )

    assert direct.hidden_states.shape[0] == 2
    assert hosted.next_token_ids.shape == (2,)
    assert hosted.cache is not None
