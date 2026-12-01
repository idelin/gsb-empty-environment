package pipeline

import "fmt"

// Direction of a pipeline rendezvous along the global virtual-stage chain.
type direction int

const (
	fwd direction = iota // activations flowing toward deeper stages
	bwd                  // gradients flowing back toward shallower stages
)

// channelID uniquely identifies a rendezvous between the two ranks adjacent to
// global virtual stage g:
//   - fwd: owner(g-1) SendForward <-> owner(g) RecvForward
//   - bwd: owner(g) SendBackward  <-> owner(g-1) RecvBackward
func channelID(dir direction, g, seq int) string {
	if dir == fwd {
		return fmt.Sprintf("fwd-g%d-n%d", g, seq)
	}
	return fmt.Sprintf("bwd-g%d-n%d", g, seq)
}

// commAction is a communication step together with its rendezvous channel.
type commAction struct {
	action Action
	// sendFirst ranks the action inside a two-action gap: lower value is
	// emitted first.
	sendFirst int
}

// insertCommunication expands a compute-only schedule into the exact ordered
// action list of every rank.
//
// Deadlock avoidance follows the parity rule: even ranks issue their Send side
// of every channel before waiting on a Receive, odd ranks do the reverse. For
// any pair of ranks connected by a channel exactly one endpoint therefore
// blocks in Receive first, so the rendezvous can always complete and no
// cyclic wait (two-rank send/send deadlock) is possible. The rendezvous graph
// itself is the acyclic global virtual-stage chain.
func insertCommunication(cfg Config, compute [][]computeOp) [][]Action {
	p := cfg.Stages
	out := make([][]Action, p)

	for r := 0; r < p; r++ {
		var actions []Action
		var gap []commAction
		fwdSeq := make(map[int]int)
		bwdSeq := make(map[int]int)
		flush := func() {
			sortGap(gap, r)
			for _, c := range gap {
				actions = append(actions, c.action)
			}
			gap = gap[:0]
		}

		for _, op := range compute[r] {
			g := r + op.v*p
			// Pre-compute rendezvous: inputs of this global stage.
			switch op.kind {
			case Forward:
				if g > 0 {
					gap = append(gap, commAction{
						action:    Action{Kind: RecvForward, MB: -1, V: -1, ChannelID: channelID(fwd, g, fwdSeq[g])},
						sendFirst: 1,
					})
					fwdSeq[g]++
				}
			case Backward:
				if g < cfg.GlobalStages()-1 {
					gap = append(gap, commAction{
						action:    Action{Kind: RecvBackward, MB: -1, V: -1, ChannelID: channelID(bwd, g+1, bwdSeq[g+1])},
						sendFirst: 1,
					})
					bwdSeq[g+1]++
				}
			}
			flush()

			actions = append(actions, Action{Kind: op.kind, MB: op.mb, V: op.v})

			// Post-compute rendezvous: outputs of this global stage.
			switch op.kind {
			case Forward:
				if g < cfg.GlobalStages()-1 {
					gap = append(gap, commAction{
						action:    Action{Kind: SendForward, MB: -1, V: -1, ChannelID: channelID(fwd, g+1, fwdSeq[g+1])},
						sendFirst: 0,
					})
					fwdSeq[g+1]++
				}
			case Backward:
				if g > 0 {
					gap = append(gap, commAction{
						action:    Action{Kind: SendBackward, MB: -1, V: -1, ChannelID: channelID(bwd, g, bwdSeq[g])},
						sendFirst: 0,
					})
					bwdSeq[g]++
				}
			}
		}
		flush()
		out[r] = actions
	}
	return out
}

// sortGap orders the (at most two) communication actions accumulated between
// compute steps. Even ranks send first, odd ranks receive first.
func sortGap(gap []commAction, rank int) {
	sendFirst := rank%2 == 0
	for i := 1; i < len(gap); i++ {
		for j := i; j > 0; j-- {
			swap := gap[j].sendFirst < gap[j-1].sendFirst
			if !sendFirst {
				swap = !swap
			}
			if swap {
				gap[j], gap[j-1] = gap[j-1], gap[j]
			}
		}
	}
}
