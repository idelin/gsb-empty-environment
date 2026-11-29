// Package pipeline generates and simulates Megatron-LM style interleaved
// 1F1B (one-forward-one-backward) pipeline-parallel schedules.
//
// The cluster is modeled as P physical pipeline stages (ranks 0..P-1).
// Each rank hosts V non-contiguous virtual model chunks, so the model is
// split into P*V logical layer chunks. Rank r owns global chunks
// v*P+r for v in [0, V). A microbatch flows forward through global chunks
// 0 -> P*V-1 and its gradient flows backward through P*V-1 -> 0. Because
// chunk v*P+P-1 (rank P-1) is followed by chunk (v+1)*P (rank 0), forward
// activations and backward gradients wrap around between the last and the
// first physical rank.
//
// Generate compiles a static per-rank operation schedule (compute plus
// matched send/recv communication) using the exact Megatron warmup
// formula min(M*V, (P-rank-1)*2+(V-1)*P), a strict 1-forward/1-backward
// steady phase, and a cooldown phase that drains the remaining backwards.
// With V=1 the schedule degenerates to the classic 1F1B schedule.
//
// Simulate executes a schedule with one goroutine per rank and
// rendezvous-style mailboxes, verifying per-microbatch chunk ordering,
// deadlock freedom, message pairing, activation release (no leaks), peak
// in-flight activation bounds, and full gradient accumulation per virtual
// chunk. It reports the makespan, bubble rate, and per-rank statistics.
package pipeline
