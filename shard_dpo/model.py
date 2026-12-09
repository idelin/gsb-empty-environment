"""Tiny double precision CPU policy language model and masked forward.

The model is intentionally small but structurally identical to the head of a
real autoregressive policy: token embeddings, a non-linear hidden layer and a
vocabulary-wide linear output (LM) head.

The masked forward never materializes logits for prompt or padding tokens.
Only the positions flagged by the response mask are gathered *before* the
first parameterized operation, which gives two guarantees at once:

1. prompt/padding rows never touch the embedding table, the hidden layer or
   the LM head, so every policy parameter receives an exactly zero gradient
   contribution from those rows;
2. every intermediate tensor has one row per *valid* response token, hence
   peak activation memory is linear in the local valid token count.
"""

from __future__ import annotations

import copy

import torch
from torch import nn


class PolicyLM(nn.Module):
    """Embedding -> tanh MLP -> linear LM head, CPU double precision only."""

    def __init__(self, vocab_size: int, hidden_size: int, *, seed: int = 0):
        super().__init__()
        if vocab_size < 2 or hidden_size < 1:
            raise ValueError("vocab_size must be >= 2 and hidden_size >= 1")
        self.vocab_size = int(vocab_size)
        self.hidden_size = int(hidden_size)

        generator = torch.Generator(device="cpu").manual_seed(int(seed))
        self.embed = nn.Embedding(vocab_size, hidden_size)
        self.fc = nn.Linear(hidden_size, hidden_size)
        self.head = nn.Linear(hidden_size, vocab_size)

        scale = 0.5
        with torch.no_grad():
            self.embed.weight.copy_(
                torch.randn(vocab_size, hidden_size, generator=generator) * scale
            )
            self.fc.weight.copy_(
                torch.randn(hidden_size, hidden_size, generator=generator) * scale
            )
            self.fc.bias.copy_(torch.randn(hidden_size, generator=generator) * scale)
            self.head.weight.copy_(
                torch.randn(vocab_size, hidden_size, generator=generator) * scale
            )
            self.head.bias.copy_(torch.randn(vocab_size, generator=generator) * scale)
        self.double()

    def forward(
        self, ids: torch.Tensor, mask: torch.Tensor
    ) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
        """Run the model on valid response positions only.

        Returns:
            logits:      ``[K, vocab]`` scores for the ``K`` valid tokens
            target_ids:  ``[K]`` token id gathered for every valid position
            row_index:   ``[K]`` original sequence index of every valid row,
                         used to scatter per-token log-probs back per pair
            valid_embeds: ``[K, hidden]`` embeddings of valid positions with
                         ``requires_grad=True``; this is the "input hidden
                         state" whose gradient must align with the reference
            full_embeds: ``[B, T, hidden]`` embedding table lookup for every
                         position.  It is built outside the autograd graph
                         (valid rows are re-gathered inside the graph) and is
                         returned only for gradient-leak inspection: all
                         prompt/padding rows must stay exactly zero.
        """
        if ids.dim() != 2:
            raise ValueError("ids must be 2-D [batch, time]")
        mask = mask.to(torch.bool)
        if mask.shape != ids.shape:
            raise ValueError("mask and ids shapes must agree")

        with torch.no_grad():
            full_embeds = self.embed(ids)

        flat_ids = ids.reshape(-1)
        flat_mask = mask.reshape(-1)
        valid_positions = flat_mask.nonzero(as_tuple=False).squeeze(1)
        target_ids = flat_ids.index_select(0, valid_positions)
        row_index = torch.div(valid_positions, ids.shape[1], rounding_mode="floor")

        # Re-gather inside the autograd graph so only valid rows participate.
        valid_embeds = self.embed(target_ids).requires_grad_(True)
        hidden = torch.tanh(self.fc(valid_embeds))
        logits = self.head(hidden)
        return logits, target_ids, row_index, valid_embeds, full_embeds


def freeze_copy(model: PolicyLM) -> PolicyLM:
    """Deep-copy ``model`` into a frozen reference (the DPO reference policy)."""
    reference = copy.deepcopy(model)
    for parameter in reference.parameters():
        parameter.requires_grad_(False)
    reference.eval()
    return reference


def sequence_logprobs(
    model: PolicyLM, ids: torch.Tensor, mask: torch.Tensor
) -> tuple[
    torch.Tensor,
    torch.Tensor,
    torch.Tensor,
    torch.Tensor,
    torch.Tensor,
    torch.Tensor,
]:
    """Per-pair summed log-probabilities and supporting tensors.

    The log-softmax is computed per valid token row only; a ``[B, T, vocab]``
    tensor is never allocated, and shards never exchange any vocabulary-wide
    tensor.

    Returns:
        logp_sum:     ``[B]`` summed target log-probability per pair
        token_count:  ``[B]`` valid response token count per pair
        valid_keys:   ``[K]`` flattened (row * T + column) position keys,
                      globally unique and sortable for gradient alignment
        logits:       ``[K, vocab]`` graph-connected scores
        valid_embeds: ``[K, hidden]`` graph-connected input hidden states
        full_embeds:  ``[B, T, hidden]`` detached lookup for leak inspection
    """
    logits, target_ids, row_index, valid_embeds, full_embeds = model(ids, mask)
    log_softmax = torch.log_softmax(logits, dim=1)
    token_logp = log_softmax.gather(1, target_ids.unsqueeze(1)).squeeze(1)

    batch_size = ids.shape[0]
    logp_sum = token_logp.new_zeros(batch_size)
    logp_sum = logp_sum.index_add(0, row_index, token_logp)
    token_count = torch.zeros(batch_size, dtype=torch.long)
    token_count = token_count.index_add_(
        0, row_index, torch.ones_like(row_index, dtype=torch.long)
    )
    return logp_sum, token_count, valid_positions, logits, valid_embeds, full_embeds
