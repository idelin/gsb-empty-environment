package bmp

import "sort"

// IsUp reports whether the peer currently has an active BMP session.
func (m *Monitor) IsUp(key PeerKey) bool {
	st, ok := m.peers[key]
	return ok && st.up
}

// DownReason returns the last Peer Down reason code and whether one occurred.
func (m *Monitor) DownReason(key PeerKey) (uint8, bool) {
	st, ok := m.peers[key]
	if !ok || st.up {
		return 0, false
	}
	return st.reason, true
}

// Routes returns a copy of the routes currently held in one peer view.
func (m *Monitor) Routes(key PeerKey, view ViewType) map[RouteKey]*RouteEntry {
	st, ok := m.peers[key]
	if !ok || st.views[view] == nil {
		return map[RouteKey]*RouteEntry{}
	}
	table := st.views[view]
	out := make(map[RouteKey]*RouteEntry, len(table))
	for k, v := range table {
		out[k] = v
	}
	return out
}

// RouteCount returns the number of routes in one peer view.
func (m *Monitor) RouteCount(key PeerKey, view ViewType) int {
	st, ok := m.peers[key]
	if !ok {
		return 0
	}
	return len(st.views[view])
}

// IsEoR reports whether an End-of-RIB marker was observed for peer/view/AFI.
func (m *Monitor) IsEoR(key PeerKey, view ViewType, eor EoRKey) bool {
	st, ok := m.peers[key]
	if !ok {
		return false
	}
	return st.eor[view][eor]
}

// EoRViews returns the observed EoR AFI/SAFI markers for one peer/view.
func (m *Monitor) EoRViews(key PeerKey, view ViewType) []EoRKey {
	st, ok := m.peers[key]
	if !ok {
		return nil
	}
	set := st.eor[view]
	out := make([]EoRKey, 0, len(set))
	for k := range set {
		out = append(out, k)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].AFI != out[j].AFI {
			return out[i].AFI < out[j].AFI
		}
		return out[i].SAFI < out[j].SAFI
	})
	return out
}

// Stat returns the tracked sample of one statistic of a peer.
func (m *Monitor) Stat(key PeerKey, typ uint16, afi uint16, safi uint8) (StatSample, bool) {
	st, ok := m.peers[key]
	if !ok {
		return StatSample{}, false
	}
	sample, ok := st.stats[statKey{Type: typ, AFI: afi, SAFI: safi}]
	if !ok {
		return StatSample{}, false
	}
	return *sample, true
}

// Stats returns all tracked statistic samples for one peer.
func (m *Monitor) Stats(key PeerKey) []StatSample {
	st, ok := m.peers[key]
	if !ok {
		return nil
	}
	out := make([]StatSample, 0, len(st.stats))
	for _, sample := range st.stats {
		out = append(out, *sample)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Type != out[j].Type {
			return out[i].Type < out[j].Type
		}
		if out[i].AFI != out[j].AFI {
			return out[i].AFI < out[j].AFI
		}
		return out[i].SAFI < out[j].SAFI
	})
	return out
}

// Peers returns all known peer keys.
func (m *Monitor) Peers() []PeerKey {
	out := make([]PeerKey, 0, len(m.peers))
	for k := range m.peers {
		out = append(out, k)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].AS != out[j].AS {
			return out[i].AS < out[j].AS
		}
		return out[i].Address != out[j].Address
	})
	return out
}

// Started reports whether an Initiation message has been processed.
func (m *Monitor) Started() bool { return m.started }

// Terminated reports whether a Termination message has been processed.
func (m *Monitor) Terminated() bool { return m.terminated }

// Reset returns the monitor to its initial, empty session state.
func (m *Monitor) Reset() {
	m.started = false
	m.terminated = false
	m.peers = map[PeerKey]*peerState{}
}

// DiffPrePost compares the Pre-Policy and Post-Policy Adj-RIB-In views of
// one peer. Routes present only in the Pre-Policy view are reported as
// rejected; routes present in both with changed LOCAL_PREF, MED or
// COMMUNITY are reported as modified.
func (m *Monitor) DiffPrePost(key PeerKey) ([]RouteDiff, error) {
	st, ok := m.peers[key]
	if !ok {
		return nil, ErrUnknownPeer
	}
	pre := st.views[ViewPrePolicyIn]
	post := st.views[ViewPostPolicyIn]
	var diffs []RouteDiff
	for rk, preEntry := range pre {
		postEntry, exists := post[rk]
		if !exists {
			diffs = append(diffs, RouteDiff{
				Kind:   DiffRejected,
				Prefix: preEntry.Prefix,
			})
			continue
		}
		diff := RouteDiff{Kind: DiffModified, Prefix: preEntry.Prefix}
		diff.LocalPref.Before = preEntry.LocalPref
		diff.LocalPref.After = postEntry.LocalPref
		diff.LocalPrefChanged = !sameUint32Ptr(preEntry.LocalPref, postEntry.LocalPref)
		diff.MED.Before = preEntry.MED
		diff.MED.After = postEntry.MED
		diff.MEDChanged = !sameUint32Ptr(preEntry.MED, postEntry.MED)
		diff.PreCommunities = preEntry.Communities
		diff.PostCommunities = postEntry.Communities
		diff.CommunitiesChanged = !sameUint32Slice(preEntry.Communities, postEntry.Communities)
		if diff.LocalPrefChanged || diff.MEDChanged || diff.CommunitiesChanged {
			diffs = append(diffs, diff)
		}
	}
	for rk, postEntry := range post {
		if _, exists := pre[rk]; !exists {
			diffs = append(diffs, RouteDiff{
				Kind:   DiffOnlyPostPolicy,
				Prefix: postEntry.Prefix,
			})
		}
	}
	sort.Slice(diffs, func(i, j int) bool {
		return prefixString(diffs[i].Prefix) < prefixString(diffs[j].Prefix)
	})
	return diffs, nil
}

func sameUint32Ptr(a, b *uint32) bool {
	if a == nil || b == nil {
		return a == b
	}
	return *a == *b
}

func sameUint32Slice(a, b []uint32) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func prefixString(p Prefix) string {
	return p.IP.String() + "/" + uitoa(int(p.PrefixLen))
}

func uitoa(v int) string {
	if v == 0 {
		return "0"
	}
	var buf [3]byte
	i := len(buf)
	for v > 0 {
		i--
		buf[i] = byte('0' + v%10)
		v /= 10
	}
	return string(buf[i:])
}
