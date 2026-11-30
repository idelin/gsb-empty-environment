package recovery

// Model is the host-supplied fixed-frame scheduler instance.
//
// MaxBudget bounds the worst-case extra frame search. HideMissingLookups
// makes missing durable receipts indistinguishable from present ones (the
// "incomplete durable receipt" case). AllowAckLost enables the uncertain last
// send, where an acknowledgment can disappear without a crash. RequireCleanClose
// makes close acceptance depend on confirmed acknowledgments rather than on
// frame delivery alone.
type Model struct {
	Name               string   `json:"name"`
	MaxBudget          int      `json:"max_budget"`
	HideMissingLookups bool     `json:"hide_missing_lookups"`
	AllowAckLost       bool     `json:"allow_ack_lost"`
	RequireCleanClose  bool     `json:"require_clean_close"`
	Initial            []*World `json:"initial"`
}

// Digest binds the certificate to this exact model definition. The digest
// covers the complete initial worlds, including hidden state, so a certificate
// cannot be replayed against a different scheduler instance.
func (m *Model) Digest() string {
	var body []byte
	add := func(s string) { body = append(body, s...); body = append(body, 0) }

	add(m.Name)
	add(itoa(m.MaxBudget))
	add(itoa(boolInt(m.HideMissingLookups)))
	add(itoa(boolInt(m.AllowAckLost)))
	add(itoa(boolInt(m.RequireCleanClose)))

	names := make([]string, 0, len(m.Initial))
	byName := map[string]*World{}
	for _, w := range m.Initial {
		names = append(names, w.Name)
		byName[w.Name] = w
	}
	// Canonical order so the digest does not depend on slice ordering.
	sortStrings(names)
	for _, n := range names {
		add(n)
		add(byName[n].StateDigest())
	}
	return hashHex("model", body)
}

// IsGoal reports whether the world has completed all required work.
func (m *Model) IsGoal(w *World) bool {
	if !w.Complete(m.RequireCleanClose) {
		return false
	}
	if m.RequireCleanClose && w.Closed[w.OpenLine] != CloseAccepted {
		return false
	}
	return true
}

// Apply executes an action in one concrete world. The returned transitions
// cover every nondeterministic outcome; deterministic actions return one.
func (m *Model) Apply(w *World, a Action) ([]Transition, error) {
	switch a.Kind {
	case ActTransmit:
		return m.applyTransmit(w, a, false)
	case ActResend:
		return m.applyTransmit(w, a, true)
	case ActReconnect:
		return m.applyReconnect(w, a)
	case ActClose:
		return m.applyClose(w, a)
	case ActLookup:
		return m.applyLookup(w, a)
	default:
		return nil, ErrUnknownAction
	}
}

func (m *Model) checkTransmit(w *World, a Action, resend bool) (*FrameGoal, *SealedFrame, error) {
	if a.Nonce == "" {
		return nil, nil, ErrEmptyNonce
	}
	goal, ok := w.Required[a.Nonce]
	if !ok {
		return nil, nil, ErrUnknownGoal
	}
	if !w.Lines[w.OpenLine].Active {
		return nil, nil, ErrLineNotOpen
	}
	if a.Line != "" && a.Line != w.OpenLine {
		return nil, nil, ErrLineNotOpen
	}
	if a.Slot != goal.Binding.Slot || goal.Binding.Slot != w.CurrentSlot {
		return nil, nil, ErrSlotMismatch
	}
	b := Binding{Epoch: a.Epoch, Plan: a.Plan, Slot: a.Slot, Tx: a.Tx}
	if !sameBinding(b, goal.Binding) {
		return nil, nil, ErrBindingMismatch
	}

	existing, sealed := w.Store[a.Nonce]
	if resend {
		if !sealed {
			return nil, nil, ErrNoSealedFrame
		}
		if !sameBinding(existing.Binding, goal.Binding) {
			return nil, nil, ErrBindingMismatch
		}
		return goal, existing, nil
	}
	if sealed {
		// The nonce is already bound to an actual seal. A fresh seal of any
		// other content is forbidden even if the caller reuses the same
		// secret: the correct move is ActResend.
		return nil, nil, ErrNonceReuse
	}
	return goal, nil, nil
}

func (m *Model) applyTransmit(w *World, a Action, resend bool) ([]Transition, error) {
	goal, _, err := m.checkTransmit(w, a, resend)
	if err != nil {
		return nil, err
	}

	nw := w.Clone()
	length := a.Length
	var frame *SealedFrame
	if resend {
		frame = nw.Store[a.Nonce]
		if length == 0 {
			length = frame.Length
		}
	} else {
		if length == 0 {
			length = frameLength(goal.Secret)
		}
		frame = &SealedFrame{
			Binding: goal.Binding,
			Nonce:   a.Nonce,
			Cipher:  m.cipher(goal.Binding, a.Nonce, goal.Secret),
			Length:  length,
			Secret:  goal.Secret,
		}
		nw.Store[a.Nonce] = frame
	}

	obs := Observation{
		Kind:   ObsTransmit,
		Line:   nw.OpenLine,
		Slot:   nw.CurrentSlot,
		Length: length,
		Nonce:  a.Nonce,
		Cipher: frame.Cipher,
	}

	// A send branches into confirmed / ack-lost only while the one-shot
	// uncertainty is still live. Once LostOnce is set, or once the frame was
	// confirmed, every later send deterministically confirms. This models a
	// single dropped acknowledgment and keeps the worst case finite.
	if !(m.AllowAckLost && goal.AckPending && !goal.LostOnce) {
		ng := nw.Required[a.Nonce]
		ng.Status = DeliveryConfirmed
		ng.AckPending = false
		ng.LostOnce = false
		ng.Delivered = true
		return []Transition{{World: nw, Obs: obs}}, nil
	}

	// Uncertain last send: the frame is delivered, but the ack may be lost.
	ack := nw.Clone()
	ag := ack.Required[a.Nonce]
	ag.Status = DeliveryConfirmed
	ag.AckPending = false
	ag.LostOnce = false
	ag.Delivered = true

	lost := nw
	lg := lost.Required[a.Nonce]
	lg.Status = DeliveryUnknown
	// The next retransmit cannot lose another ack, which bounds the search.
	lg.AckPending = false
	lg.LostOnce = true
	lg.Delivered = true

	return []Transition{
		{World: ack, Obs: obs},
		{World: lost, Obs: obs},
	}, nil
}

func (m *Model) applyReconnect(w *World, a Action) ([]Transition, error) {
	line := a.Line
	if line == "" {
		line = w.OpenLine
	}
	ls, ok := w.Lines[line]
	if !ok {
		return nil, ErrUnknownLine
	}
	if ls.Active {
		return nil, ErrLineStillOpen
	}
	if len(ls.Successors) == 0 {
		return nil, ErrNoSuccessor
	}

	seen := map[LineID]bool{}
	out := make([]Transition, 0, len(ls.Successors))
	for _, to := range ls.Successors {
		if seen[to] {
			continue
		}
		seen[to] = true
		nw := w.Clone()
		nw.OpenLine = to
		nw.CurrentSlot = a.Slot
		nw.Lines[to] = LineState{Active: true}
		out = append(out, Transition{
			World: nw,
			Obs:   Observation{Kind: ObsReconnect, Line: line, To: to, Slot: a.Slot},
		})
	}
	return out, nil
}

func (m *Model) applyClose(w *World, a Action) ([]Transition, error) {
	line := a.Line
	if line == "" {
		line = w.OpenLine
	}
	ls, ok := w.Lines[line]
	if !ok {
		return nil, ErrUnknownLine
	}
	if !ls.Active {
		return nil, ErrLineNotOpen
	}

	nw := w.Clone()
	if existing, ok := nw.Closed[line]; ok {
		return []Transition{{
			World: nw,
			Obs:   Observation{Kind: ObsClose, Line: line, Result: existing},
		}}, nil
	}

	accepted := nw.Complete(m.RequireCleanClose)
	result := CloseRejected
	if accepted {
		result = CloseAccepted
	}
	nw.Closed[line] = result
	active := nw.Lines[line]
	active.Active = false
	nw.Lines[line] = active
	return []Transition{{
		World: nw,
		Obs:   Observation{Kind: ObsClose, Line: line, Result: result},
	}}, nil
}

func (m *Model) applyLookup(w *World, a Action) ([]Transition, error) {
	if a.Nonce == "" {
		return nil, ErrEmptyNonce
	}
	frame, ok := w.Store[a.Nonce]
	nw := w.Clone()

	if m.HideMissingLookups {
		// Incomplete durable receipts: the host only learns that a lookup was
		// attempted. Present and absent frames return the identical public
		// observation, so the belief cannot be split by store membership.
		return []Transition{{
			World: nw,
			Obs:   Observation{Kind: ObsLookup, Nonce: a.Nonce, Found: TriUnknown},
		}}, nil
	}

	switch {
	case ok:
		return []Transition{{
			World: nw,
			Obs: Observation{
				Kind:   ObsLookup,
				Nonce:  a.Nonce,
				Found:  TriPresent,
				Length: frame.Length,
				Cipher: frame.Cipher,
			},
		}}, nil
	default:
		return []Transition{{
			World: nw,
			Obs:   Observation{Kind: ObsLookup, Nonce: a.Nonce, Found: TriAbsent},
		}}, nil
	}
}

func (m *Model) cipher(b Binding, nonce, secret string) string {
	return hashHex("seal", []byte(joinDigest(
		b.Digest(), nonce, secret, itoa(int(b.Epoch)),
	)))
}

func frameLength(secret string) int {
	if len(secret) == 0 {
		return 1
	}
	return len(secret)
}

func sortStrings(s []string) {
	for i := 1; i < len(s); i++ {
		for j := i; j > 0 && s[j-1] > s[j]; j-- {
			s[j-1], s[j] = s[j], s[j-1]
		}
	}
}
