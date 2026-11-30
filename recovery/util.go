package recovery

import (
	"crypto/sha256"
	"encoding/hex"
	"sort"
	"strconv"
)

func itoa(v int) string { return strconv.Itoa(v) }

// joinDigest builds a deterministic, length-prefixed digest over parts.
func joinDigest(parts ...string) string {
	h := sha256.New()
	for _, p := range parts {
		var lenBuf [16]byte
		n := strconv.AppendInt(lenBuf[:0], int64(len(p)), 10)
		_, _ = h.Write(n)
		_, _ = h.Write([]byte(":"))
		_, _ = h.Write([]byte(p))
	}
	return hex.EncodeToString(h.Sum(nil))
}

func hashHex(prefix string, body []byte) string {
	h := sha256.New()
	_, _ = h.Write([]byte(prefix))
	_, _ = h.Write([]byte{0})
	_, _ = h.Write(body)
	return hex.EncodeToString(h.Sum(nil))
}

func sortedLineIDs(m map[LineID]LineState) []LineID {
	out := make([]LineID, 0, len(m))
	for id := range m {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

func sortedNonces(m map[string]*FrameGoal) []string {
	out := make([]string, 0, len(m))
	for n := range m {
		out = append(out, n)
	}
	sort.Strings(out)
	return out
}

func sortedStoreNonces(m map[string]*SealedFrame) []string {
	out := make([]string, 0, len(m))
	for n := range m {
		out = append(out, n)
	}
	sort.Strings(out)
	return out
}

func sortedClosedLines(m map[LineID]CloseResult) []LineID {
	out := make([]LineID, 0, len(m))
	for id := range m {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// Clone returns a deep copy of the world so transitions cannot alias state.
func (w *World) Clone() *World {
	c := &World{
		Name:            w.Name,
		SecretTaskEnded: w.SecretTaskEnded,
		OpenLine:        w.OpenLine,
		CurrentSlot:     w.CurrentSlot,
		Lines:           make(map[LineID]LineState, len(w.Lines)),
		Store:           make(map[string]*SealedFrame, len(w.Store)),
		Required:        make(map[string]*FrameGoal, len(w.Required)),
		Closed:          make(map[LineID]CloseResult, len(w.Closed)),
	}
	for id, ls := range w.Lines {
		succ := append([]LineID(nil), ls.Successors...)
		c.Lines[id] = LineState{Active: ls.Active, Successors: succ}
	}
	for n, f := range w.Store {
		fc := *f
		c.Store[n] = &fc
	}
	for n, g := range w.Required {
		gc := *g
		c.Required[n] = &gc
	}
	for id, r := range w.Closed {
		c.Closed[id] = r
	}
	return c
}

// Complete reports whether every required frame has been acknowledged.
// Delivery without acknowledgment never counts: the whole recovery problem is
// precisely that the host cannot prove such a frame arrived. The flag only
// matters for close acceptance in IsGoal.
func (w *World) Complete(requireCleanClose bool) bool {
	for _, g := range w.Required {
		if g.Status != DeliveryConfirmed {
			return false
		}
	}
	return true
}

func sameBinding(a, b Binding) bool {
	return a.Epoch == b.Epoch && a.Plan == b.Plan && a.Slot == b.Slot && a.Tx == b.Tx
}

// StateDigest hashes the full concrete world state. The hidden flag is part
// of the digest, so two worlds that differ only by secret task state stay
// distinct inside a belief even though no observation can separate them.
func (w *World) StateDigest() string {
	var body []byte
	add := func(s string) { body = append(body, s...); body = append(body, 0) }

	add(itoa(int(w.CurrentSlot)))
	add(string(w.OpenLine))
	add(itoa(boolInt(w.SecretTaskEnded)))

	for _, id := range sortedLineIDs(w.Lines) {
		ls := w.Lines[id]
		add(string(id))
		add(itoa(boolInt(ls.Active)))
		for _, s := range ls.Successors {
			add(string(s))
		}
	}
	for _, n := range sortedStoreNonces(w.Store) {
		f := w.Store[n]
		add(n)
		add(f.Binding.Digest())
		add(f.Cipher)
		add(itoa(f.Length))
		add(f.Secret)
	}
	for _, n := range sortedNonces(w.Required) {
		g := w.Required[n]
		add(n)
		add(g.Binding.Digest())
		add(g.Secret)
		add(itoa(boolInt(g.Delivered)))
		add(itoa(int(g.Status)))
		add(itoa(boolInt(g.AckPending)))
		add(itoa(boolInt(g.LostOnce)))
	}
	for _, id := range sortedClosedLines(w.Closed) {
		add(string(id))
		add(itoa(int(w.Closed[id])))
	}
	return hashHex("world", body)
}

func boolInt(b bool) int {
	if b {
		return 1
	}
	return 0
}
