package evpn

import (
	"encoding/json"
	"fmt"
	"net/netip"
	"sort"
)

// FDBEntry is a compiled layer-2 forwarding entry for one VTEP.
type FDBEntry struct {
	VLAN     uint32       `json:"vlan"`
	MAC      MAC          `json:"mac"`
	IP       netip.Addr   `json:"ip,omitempty"`
	IPs      []netip.Addr `json:"ips,omitempty"`
	VNI      uint32       `json:"vni,omitempty"`
	ESI      ESI          `json:"esi,omitempty"`
	Local    bool         `json:"local,omitempty"`
	NextHops []netip.Addr `json:"next_hops,omitempty"`
	ECMP     bool         `json:"ecmp,omitempty"`
	Sticky   bool         `json:"sticky,omitempty"`
	Seq      uint32       `json:"seq"`
}

// BUMEntry is one replication target in a VTEP's BUM flooding table.
type BUMEntry struct {
	VLAN uint32     `json:"vlan"`
	VTEP netip.Addr `json:"vtep"`
	VNI  uint32     `json:"vni,omitempty"`
	ESI  ESI        `json:"esi,omitempty"`
	DF   bool       `json:"df"`
}

// IRBNextHop is a remote VTEP and its L3 VNI for symmetric IRB.
type IRBNextHop struct {
	VTEP netip.Addr `json:"vtep"`
	VNI  uint32     `json:"vni,omitempty"`
}

// IRBRoute is a compiled type-5 prefix route.
type IRBRoute struct {
	Prefix    netip.Prefix `json:"prefix"`
	GatewayIP netip.Addr   `json:"gateway_ip,omitempty"`
	VNI       uint32       `json:"vni,omitempty"`
	ESI       ESI          `json:"esi,omitempty"`
	Local     bool         `json:"local,omitempty"`
	NextHops  []IRBNextHop `json:"next_hops,omitempty"`
	ECMP      bool         `json:"ecmp,omitempty"`
	Symmetric bool         `json:"symmetric"`
}

// NextHopIPs returns only the VTEP addresses.
func (r IRBRoute) NextHopIPs() []netip.Addr {
	out := make([]netip.Addr, 0, len(r.NextHops))
	for _, nh := range r.NextHops {
		out = append(out, nh.VTEP)
	}
	return out
}

// ForwardingState is the compiled forwarding view of one VTEP.
type ForwardingState struct {
	VTEP   netip.Addr `json:"vtep"`
	FDB    []FDBEntry `json:"fdb"`
	BUM    []BUMEntry `json:"bum"`
	IRB    []IRBRoute `json:"irb"`
	Frozen []MACKey   `json:"frozen,omitempty"`
}

// Layer2FDB returns the FDB slice.
func (s ForwardingState) Layer2FDB() []FDBEntry { return s.FDB }

// LookupMAC finds an FDB entry.
func (s ForwardingState) LookupMAC(vlan uint32, mac MAC) (FDBEntry, bool) {
	for _, entry := range s.FDB {
		if entry.VLAN == vlan && entry.MAC == mac {
			return entry, true
		}
	}
	return FDBEntry{}, false
}

// Lookup is an alias for LookupMAC.
func (s ForwardingState) Lookup(vlan uint32, mac MAC) (FDBEntry, bool) {
	return s.LookupMAC(vlan, mac)
}

// BUMForVLAN returns the BUM replication targets for a VLAN.
func (s ForwardingState) BUMForVLAN(vlan uint32) []BUMEntry {
	var out []BUMEntry
	for _, entry := range s.BUM {
		if entry.VLAN == vlan {
			out = append(out, entry)
		}
	}
	return out
}

// IRBForPrefix finds a compiled type-5 route.
func (s ForwardingState) IRBForPrefix(prefix netip.Prefix) (IRBRoute, bool) {
	prefix = PrefixOf(prefix)
	for _, route := range s.IRB {
		if route.Prefix == prefix {
			return route, true
		}
	}
	return IRBRoute{}, false
}

// Compile returns the forwarding state of every registered VTEP.
func (cp *ControlPlane) Compile() map[netip.Addr]ForwardingState {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	out := make(map[netip.Addr]ForwardingState, len(cp.vteps))
	for ip := range cp.vteps {
		out[ip] = cp.compileVTEPLocked(ip)
	}
	return out
}

// CompileVTEP returns the forwarding state of one VTEP.
func (cp *ControlPlane) CompileVTEP(ip netip.Addr) ForwardingState {
	ip = normalizeAddr(ip)
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	return cp.compileVTEPLocked(ip)
}

// FDB returns the compiled layer-2 table for a VTEP.
func (cp *ControlPlane) FDB(vtep netip.Addr) []FDBEntry {
	return cp.CompileVTEP(vtep).FDB
}

// BUMTable returns the compiled BUM replication table for a VTEP.
func (cp *ControlPlane) BUMTable(vtep netip.Addr) []BUMEntry {
	return cp.CompileVTEP(vtep).BUM
}

// IRBTable returns the compiled symmetric IRB table for a VTEP.
func (cp *ControlPlane) IRBTable(vtep netip.Addr) []IRBRoute {
	return cp.CompileVTEP(vtep).IRB
}

// Snapshots returns forwarding states in VTEP order.
func (cp *ControlPlane) Snapshots() []ForwardingState {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	ips := make([]netip.Addr, 0, len(cp.vteps))
	for ip := range cp.vteps {
		ips = append(ips, ip)
	}
	sort.Slice(ips, func(i, j int) bool { return ips[i].Less(ips[j]) })
	out := make([]ForwardingState, 0, len(ips))
	for _, ip := range ips {
		out = append(out, cp.compileVTEPLocked(ip))
	}
	return out
}

// Snapshot is an alias for Snapshots.
func (cp *ControlPlane) Snapshot() []ForwardingState { return cp.Snapshots() }

// CompileJSON exports all per-VTEP forwarding states as a JSON array.
func (cp *ControlPlane) CompileJSON() ([]byte, error) {
	return json.Marshal(cp.Snapshots())
}

func (cp *ControlPlane) compileVTEPLocked(vtep netip.Addr) ForwardingState {
	state := ForwardingState{VTEP: vtep}

	// Layer-2 FDB.
	for key, ms := range cp.macs {
		if ms.frozen {
			state.Frozen = append(state.Frozen, key)
			continue
		}
		var active []*MACPath
		local := false
		for id, p := range ms.paths {
			if !ms.active[id] {
				continue
			}
			active = append(active, p)
			if p.Origin == vtep {
				local = true
			}
		}
		if len(active) == 0 {
			continue
		}
		entry := FDBEntry{
			VLAN:  key.VLAN,
			MAC:   key.MAC,
			Local: local,
		}
		ipSet := make(map[netip.Addr]struct{})
		hopSet := make(map[netip.Addr]struct{})
		var primary *MACPath
		for _, p := range active {
			if primary == nil || betterPath(p, primary) {
				primary = p
			}
			if p.IP.IsValid() {
				ipSet[p.IP] = struct{}{}
			}
			if !local && p.Origin != vtep {
				hopSet[p.Origin] = struct{}{}
			}
			if p.Mobility.Sticky {
				entry.Sticky = true
			}
			if p.Mobility.Seq > entry.Seq {
				entry.Seq = p.Mobility.Seq
			}
		}
		if primary != nil {
			entry.VNI = primary.EffectiveVNI()
			entry.ESI = primary.ESI
		}
		for ip := range ipSet {
			entry.IPs = append(entry.IPs, ip)
		}
		sort.Slice(entry.IPs, func(i, j int) bool { return entry.IPs[i].Less(entry.IPs[j]) })
		if len(entry.IPs) > 0 {
			entry.IP = entry.IPs[0]
		}
		if !local {
			for hop := range hopSet {
				entry.NextHops = append(entry.NextHops, hop)
			}
			sort.Slice(entry.NextHops, func(i, j int) bool { return entry.NextHops[i].Less(entry.NextHops[j]) })
			if len(entry.NextHops) == 0 {
				continue
			}
		}
		entry.ECMP = len(entry.NextHops) > 1
		state.FDB = append(state.FDB, entry)
	}
	sort.Slice(state.FDB, func(i, j int) bool {
		if state.FDB[i].VLAN != state.FDB[j].VLAN {
			return state.FDB[i].VLAN < state.FDB[j].VLAN
		}
		return macLess(state.FDB[i].MAC, state.FDB[j].MAC)
	})
	sortMACKeys(state.Frozen)

	// BUM replication table.
	bumByVLAN := cp.bumRoutesLocked()
	vlans := make([]uint32, 0, len(bumByVLAN))
	for vlan := range bumByVLAN {
		vlans = append(vlans, vlan)
	}
	sort.Slice(vlans, func(i, j int) bool { return vlans[i] < vlans[j] })
	ingressESI := func(vlan uint32) ESI {
		return cp.vtepESILocked(vtep, vlan)
	}
	for _, vlan := range vlans {
		routes := bumByVLAN[vlan]
		ingress := ingressESI(vlan)
		origins := make([]netip.Addr, 0, len(routes))
		for origin := range routes {
			origins = append(origins, origin)
		}
		sort.Slice(origins, func(i, j int) bool { return origins[i].Less(origins[j]) })
		for _, origin := range origins {
			if origin == vtep {
				continue
			}
			r := routes[origin]
			esi := cp.vtepESILocked(origin, vlan)
			df := true
			if !esi.IsZero() {
				// Split horizon: never replicate back onto the segment
				// through which the BUM frame arrived.
				if ingress == esi {
					continue
				}
				elected, ok := cp.electDFLocked(esi, vlan)
				if !ok || elected != origin {
					continue
				}
				df = true
			}
			state.BUM = append(state.BUM, BUMEntry{
				VLAN: vlan,
				VTEP: origin,
				VNI:  r.EffectiveVNI(),
				ESI:  esi,
				DF:   df,
			})
		}
	}
	sort.Slice(state.BUM, func(i, j int) bool {
		if state.BUM[i].VLAN != state.BUM[j].VLAN {
			return state.BUM[i].VLAN < state.BUM[j].VLAN
		}
		return state.BUM[i].VTEP.Less(state.BUM[j].VTEP)
	})

	// Symmetric IRB table from type-5 routes.
	grouped := make(map[netip.Prefix][]Route)
	for _, prefixes := range cp.prefix {
		for prefix, r := range prefixes {
			grouped[prefix] = append(grouped[prefix], r)
		}
	}
	prefixes := make([]netip.Prefix, 0, len(grouped))
	for prefix := range grouped {
		prefixes = append(prefixes, prefix)
	}
	sort.Slice(prefixes, func(i, j int) bool { return prefixes[i].String() < prefixes[j].String() })
	for _, prefix := range prefixes {
		paths := grouped[prefix]
		best := paths[0]
		for _, r := range paths[1:] {
			if r.Origin.Less(best.Origin) {
				best = r
			}
		}
		activeESI := best.ESI
		var active []Route
		for _, r := range paths {
			if activeESI.IsZero() {
				if r.Origin == best.Origin {
					active = append(active, r)
				}
			} else if r.ESI == activeESI {
				active = append(active, r)
			}
		}
		entry := IRBRoute{
			Prefix:    prefix,
			GatewayIP: best.GatewayIP,
			VNI:       best.EffectiveVNI(),
			ESI:       activeESI,
			Symmetric: true,
		}
		for _, r := range active {
			if r.Origin == vtep {
				entry.Local = true
			}
		}
		if !entry.Local {
			for _, r := range active {
				if r.Origin == vtep {
					continue
				}
				entry.NextHops = append(entry.NextHops, IRBNextHop{VTEP: r.Origin, VNI: r.EffectiveVNI()})
			}
			sort.Slice(entry.NextHops, func(i, j int) bool {
				return entry.NextHops[i].VTEP.Less(entry.NextHops[j].VTEP)
			})
			if len(entry.NextHops) == 0 {
				continue
			}
		}
		entry.ECMP = len(entry.NextHops) > 1
		state.IRB = append(state.IRB, entry)
	}

	return state
}

// bumRoutesLocked groups type-3 routes by VLAN. An Ethernet Tag of zero is a
// wildcard that covers every known VLAN.
func (cp *ControlPlane) bumRoutesLocked() map[uint32]map[netip.Addr]Route {
	vlanSet := make(map[uint32]struct{})
	for _, imets := range cp.imets {
		for tag := range imets {
			if tag != 0 {
				vlanSet[tag] = struct{}{}
			}
		}
	}
	for key := range cp.macs {
		vlanSet[key.VLAN] = struct{}{}
	}
	wildcard := false
	for _, imets := range cp.imets {
		if _, ok := imets[0]; ok {
			wildcard = true
		}
	}
	if len(vlanSet) == 0 && wildcard {
		vlanSet[0] = struct{}{}
	}

	out := make(map[uint32]map[netip.Addr]Route)
	for vlan := range vlanSet {
		out[vlan] = make(map[netip.Addr]Route)
	}
	for origin, imets := range cp.imets {
		if r, ok := imets[0]; ok {
			for vlan := range vlanSet {
				out[vlan][origin] = r
			}
		}
		for tag, r := range imets {
			if tag == 0 {
				continue
			}
			if _, ok := out[tag]; !ok {
				out[tag] = make(map[netip.Addr]Route)
			}
			out[tag][origin] = r
		}
	}
	return out
}

// vtepESILocked resolves the ESI a VTEP uses for a VLAN. A per-EVI A-D
// route takes precedence over the per-ES A-D route.
func (cp *ControlPlane) vtepESILocked(origin netip.Addr, vlan uint32) ESI {
	ads := cp.ads[origin]
	if len(ads) == 0 {
		return ESI{}
	}
	var exact, perES []ESI
	for key := range ads {
		switch key.EthTag {
		case vlan:
			exact = append(exact, key.ESI)
		case PerESEthernetTag:
			perES = append(perES, key.ESI)
		}
	}
	if len(exact) > 0 {
		return lowestESI(exact)
	}
	if len(perES) > 0 {
		return lowestESI(perES)
	}
	return ESI{}
}

func lowestESI(list []ESI) ESI {
	best := list[0]
	for _, esi := range list[1:] {
		if esi.String() < best.String() {
			best = esi
		}
	}
	return best
}

// DFCandidates returns the PE IPs attached to esi that are eligible to be DF
// for vlan.
func (cp *ControlPlane) DFCandidates(esi ESI, vlan uint32) []netip.Addr {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	return cp.dfCandidatesLocked(esi, vlan)
}

func (cp *ControlPlane) dfCandidatesLocked(esi ESI, vlan uint32) []netip.Addr {
	if esi.IsZero() {
		return nil
	}
	var out []netip.Addr
	for origin, ads := range cp.ads {
		for key := range ads {
			if key.ESI != esi {
				continue
			}
			if key.EthTag == PerESEthernetTag || key.EthTag == vlan {
				out = append(out, origin)
				break
			}
		}
	}
	return SortedCandidates(out)
}

// DF returns the Designated Forwarder for an ESI/VLAN.
func (cp *ControlPlane) DF(esi ESI, vlan uint32) (netip.Addr, bool) {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	return cp.electDFLocked(esi, vlan)
}

func (cp *ControlPlane) electDFLocked(esi ESI, vlan uint32) (netip.Addr, bool) {
	candidates := cp.dfCandidatesLocked(esi, vlan)
	if len(candidates) == 0 {
		return netip.Addr{}, false
	}
	df, err := ElectDF(esi, vlan, candidates, cp.cfg.DFAlgorithm)
	if err != nil {
		return netip.Addr{}, false
	}
	return df, true
}

// SetDFAlgorithm changes the election algorithm and makes the new result
// visible to subsequent compilations.
func (cp *ControlPlane) SetDFAlgorithm(algo DFAlgorithm) error {
	if !algo.Valid() || algo == "" {
		return fmt.Errorf("evpn: unknown DF algorithm %q", algo)
	}
	cp.mu.Lock()
	defer cp.mu.Unlock()
	cp.cfg.DFAlgorithm = algo
	return nil
}

// AdvertiseSet returns the routes a VTEP would export. Frozen MACs are
// suppressed, which is the "stop advertising" half of flapping control.
func (cp *ControlPlane) AdvertiseSet(origin netip.Addr) []Route {
	origin = normalizeAddr(origin)
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	var out []Route
	for _, r := range cp.ads[origin] {
		out = append(out, r)
	}
	for _, ms := range cp.macs {
		if ms.frozen {
			continue
		}
		for id, p := range ms.paths {
			if p.Origin != origin || !p.Local || !ms.active[id] {
				continue
			}
			out = append(out, p.Route)
		}
	}
	for _, r := range cp.imets[origin] {
		out = append(out, r)
	}
	for _, r := range cp.prefix[origin] {
		out = append(out, r)
	}
	sortRoutes(out)
	return out
}

// IsAdvertised reports whether a MAC would currently be exported by origin.
func (cp *ControlPlane) IsAdvertised(origin netip.Addr, vlan uint32, mac MAC) bool {
	origin = normalizeAddr(origin)
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	ms := cp.macs[MACKey{VLAN: vlan, MAC: mac}]
	if ms == nil || ms.frozen {
		return false
	}
	for id, p := range ms.paths {
		if p.Origin == origin && p.Local && ms.active[id] {
			return true
		}
	}
	return false
}
