package stream

// Windows returns the current materialized window aggregates in
// deterministic (window start, record key) order. It is intended for
// verification after recovery; production callers consume Output instead.
func (op *Operator) Windows() []WindowResult {
	op.mu.Lock()
	defer op.mu.Unlock()
	entries := op.state.PrefixSnapshot(encodeKey(windowKeyPrefix))
	out := make([]WindowResult, 0, len(entries))
	for _, entry := range entries {
		st := decodeWindowState(entry.Value)
		out = append(out, WindowResult{
			Key:       decodeRecordKey(entry.Key),
			Window:    st.Window,
			Value:     op.agg.Result(st.Acc),
			Corrected: st.Fired,
		})
	}
	sortWindowResults(out)
	return out
}

func sortWindowResults(in []WindowResult) {
	for i := 1; i < len(in); i++ {
		for j := i; j > 0; j-- {
			a, b := in[j-1], in[j]
			if a.Window.Start < b.Window.Start ||
				(a.Window.Start == b.Window.Start && a.Key < b.Key) {
				break
			}
			in[j-1], in[j] = b, a
		}
	}
}
