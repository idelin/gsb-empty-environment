package recovery

import "sort"

// Belief is the set of concrete worlds compatible with the common public
// history. A strategy only ever sees the belief, never a single world.
// Worlds with identical state digests are merged.
type Belief struct {
	digests []string
	worlds  map[string]*World
}

// NewBelief builds the initial belief from the host's possible worlds.
func NewBelief(worlds []*World) *Belief {
	b := &Belief{worlds: map[string]*World{}}
	for _, w := range worlds {
		d := w.StateDigest()
		if _, ok := b.worlds[d]; !ok {
			b.digests = append(b.digests, d)
			b.worlds[d] = w
		}
	}
	sort.Strings(b.digests)
	return b
}

// Digest identifies the belief by the sorted set of its state digests.
func (b *Belief) Digest() string {
	return joinDigest(append([]string{"belief"}, b.digests...)...)
}

// Size returns the number of distinct concrete worlds in the belief.
func (b *Belief) Size() int { return len(b.digests) }

// Worlds returns the representative concrete worlds (one per state digest).
func (b *Belief) Worlds() []*World {
	out := make([]*World, 0, len(b.digests))
	for _, d := range b.digests {
		out = append(out, b.worlds[d])
	}
	return out
}

// Goal reports whether every world in the belief has completed.
func (b *Belief) Goal(m *Model) bool {
	for _, w := range b.worlds {
		if !m.IsGoal(w) {
			return false
		}
	}
	return true
}

// ObservationBranch is one public-observation successor of an action.
type ObservationBranch struct {
	Obs    Observation
	Belief *Belief
}

// ActionOutcome is the full result of choosing an action in a belief.
type ActionOutcome struct {
	Action   Action
	Cost     int
	Branches []ObservationBranch
}

// LegalActions enumerates the distinct actions that are legal in every world
// of the belief, grouped by their public observations. No hidden state is
// consulted while choosing which actions to present.
func (m *Model) LegalActions(b *Belief) []ActionOutcome {
	actions := m.candidateActions(b)
	out := make([]ActionOutcome, 0, len(actions))
	for _, a := range actions {
		outcome, ok := m.evaluate(b, a)
		if ok {
			out = append(out, outcome)
		}
	}
	sortOutcomes(out)
	return out
}

func (m *Model) evaluate(b *Belief, a Action) (ActionOutcome, bool) {
	groups := map[Observation][]*World{}
	var order []Observation

	for _, w := range b.Worlds() {
		trs, err := m.Apply(w, a)
		if err != nil {
			return ActionOutcome{}, false
		}
		for _, tr := range trs {
			if _, ok := groups[tr.Obs]; !ok {
				order = append(order, tr.Obs)
			}
			groups[tr.Obs] = append(groups[tr.Obs], tr.World)
		}
	}

	branches := make([]ObservationBranch, 0, len(order))
	for _, obs := range order {
		branches = append(branches, ObservationBranch{
			Obs:    obs,
			Belief: NewBelief(groups[obs]),
		})
	}
	return ActionOutcome{
		Action:   a,
		Cost:     frameCost(a.Kind),
		Branches: branches,
	}, true
}

func frameCost(k ActionKind) int {
	if k == ActTransmit || k == ActResend {
		return 1
	}
	return 0
}

func (m *Model) candidateActions(b *Belief) []Action {
	first := b.Worlds()[0]
	var actions []Action

	// Close request on the currently open line.
	if first.Lines[first.OpenLine].Active {
		actions = append(actions, Action{Kind: ActClose, Line: first.OpenLine})
	}

	// Reconnect requests for any known disconnected line with successors.
	for id, ls := range first.Lines {
		if !ls.Active && len(ls.Successors) > 0 {
			actions = append(actions, Action{Kind: ActReconnect, Line: id, Slot: first.CurrentSlot})
		}
	}

	// Lookups and frame actions for every public nonce.
	nonces := sortedNonces(first.Required)
	for _, n := range nonces {
		goal := first.Required[n]
		actions = append(actions, Action{Kind: ActLookup, Nonce: n})

		_, sealed := first.Store[n]
		if sealed {
			frame := first.Store[n]
			actions = append(actions, Action{
				Kind:   ActResend,
				Line:   first.OpenLine,
				Slot:   goal.Binding.Slot,
				Epoch:  goal.Binding.Epoch,
				Plan:   goal.Binding.Plan,
				Tx:     goal.Binding.Tx,
				Nonce:  n,
				Length: frame.Length,
			})
		} else {
			actions = append(actions, Action{
				Kind:   ActTransmit,
				Line:   first.OpenLine,
				Slot:   goal.Binding.Slot,
				Epoch:  goal.Binding.Epoch,
				Plan:   goal.Binding.Plan,
				Tx:     goal.Binding.Tx,
				Nonce:  n,
				Secret: goal.Secret,
				Length: frameLength(goal.Secret),
			})
		}
	}

	// Deduplicate structurally identical candidates.
	seen := map[Action]bool{}
	uniq := actions[:0]
	for _, a := range actions {
		if seen[a] {
			continue
		}
		seen[a] = true
		uniq = append(uniq, a)
	}
	return uniq
}

func sortOutcomes(out []ActionOutcome) {
	sort.Slice(out, func(i, j int) bool {
		return actionKey(out[i].Action) < actionKey(out[j].Action)
	})
}

func actionKey(a Action) string {
	return joinDigest(
		itoa(int(a.Kind)), string(a.Line), itoa(int(a.Slot)),
		itoa(int(a.Epoch)), a.Plan, string(a.Tx), a.Nonce, a.Secret,
		itoa(a.Length),
	)
}
