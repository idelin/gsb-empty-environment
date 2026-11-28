package evpn

import "net/netip"

// Convenience aliases for the unified Route representation. The concrete
// route type is selected by Route.Type.
type (
	EVPNRoute                  = Route
	EthernetAutoDiscovery      = Route
	EthernetAutoDiscoveryRoute = Route
	EthernetADRoute            = Route
	MACIPAdvertisement         = Route
	MACIPRoute                 = Route
	InclusiveMulticast         = Route
	InclusiveMulticastRoute    = Route
	IMETRoute                  = Route
	IPPrefixRoute              = Route
)

// Control-plane aliases.
type (
	Fabric         = ControlPlane
	EVPNController = ControlPlane
)

// Forwarding-table aliases.
type (
	VTEPForwardingState = ForwardingState
	L2FDBEntry          = FDBEntry
	BUMForwardEntry     = BUMEntry
	IRBRoutingEntry     = IRBRoute
)

// NewFabric constructs a ControlPlane.
func NewFabric(cfg ...Config) *ControlPlane { return NewControlPlane(cfg...) }

// NewEVPNController constructs a ControlPlane.
func NewEVPNController(cfg ...Config) *ControlPlane { return NewControlPlane(cfg...) }

// Learn is an alias for LearnLocal.
func (cp *ControlPlane) Learn(r Route) (Result, error) { return cp.LearnLocal(r) }

// Announce is an alias for Advertise.
func (cp *ControlPlane) Announce(r Route) (Result, error) { return cp.Advertise(r) }

// AdvertiseFrom advertises an NLRI-only route, filling its origin from the
// BGP peer that sent it.
func (cp *ControlPlane) AdvertiseFrom(origin netip.Addr, r Route) (Result, error) {
	if !r.Origin.IsValid() {
		r.Origin = normalizeAddr(origin)
		r.NextHop = normalizeAddr(origin)
	}
	return cp.Advertise(r)
}

// WithdrawRouteFrom withdraws an NLRI-only route, filling its origin from the
// BGP peer that sent it.
func (cp *ControlPlane) WithdrawRouteFrom(origin netip.Addr, r Route) Result {
	if !r.Origin.IsValid() {
		r.Origin = normalizeAddr(origin)
		r.NextHop = normalizeAddr(origin)
	}
	return cp.WithdrawRoute(r)
}

// WithdrawVTEP removes all routes owned by a VTEP.
func (cp *ControlPlane) WithdrawVTEP(origin netip.Addr) MassWithdraw {
	return cp.WithdrawOrigin(origin)
}

// CompileAll is an alias for Compile.
func (cp *ControlPlane) CompileAll() map[netip.Addr]ForwardingState { return cp.Compile() }

// CompileForwarding is an alias for Compile.
func (cp *ControlPlane) CompileForwarding() map[netip.Addr]ForwardingState {
	return cp.Compile()
}

// ParseRoutes is an alias for ParseNLRI.
func ParseRoutes(data []byte) ([]Route, error) { return ParseNLRI(data) }

// ParseNLRIFrom decodes NLRIs and fills any missing origin with the BGP peer
// address.
func ParseNLRIFrom(origin netip.Addr, data []byte) ([]Route, error) {
	routes, err := ParseNLRI(data)
	if err != nil {
		return nil, err
	}
	origin = normalizeAddr(origin)
	for i := range routes {
		if !routes[i].Origin.IsValid() {
			routes[i].Origin = origin
			routes[i].NextHop = origin
		}
	}
	return routes, nil
}

// EncodeRoute is an alias for MarshalNLRI.
func EncodeRoute(r Route) ([]byte, error) { return MarshalNLRI(r) }

// NewMAC parses a MAC address.
func NewMAC(s string) (MAC, error) { return ParseMAC(s) }

// NewESI parses an Ethernet Segment Identifier.
func NewESI(s string) (ESI, error) { return ParseESI(s) }

// NewRouteDistinguisher creates an RD from an ASN and assigned value.
func NewRouteDistinguisher(asn, assigned uint32) RD { return NewRD(asn, assigned) }

// ElectDesignatedForwarder is an alias for ElectDF.
func ElectDesignatedForwarder(esi ESI, vlan uint32, candidates []netip.Addr, algo DFAlgorithm) (netip.Addr, error) {
	return ElectDF(esi, vlan, candidates, algo)
}
