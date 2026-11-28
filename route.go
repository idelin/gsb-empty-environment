package evpn

import (
	"fmt"
	"net/netip"
	"strings"
)

// RouteType is the EVPN NLRI route type (RFC 7432 and RFC 9136).
type RouteType uint8

const (
	// RouteTypeEthernetAutoDiscovery is the Ethernet A-D route (type 1).
	RouteTypeEthernetAutoDiscovery RouteType = 1
	// RouteTypeMACIPAdvertisement is the MAC/IP Advertisement route (type 2).
	RouteTypeMACIPAdvertisement RouteType = 2
	// RouteTypeInclusiveMulticast is the Inclusive Multicast Ethernet Tag
	// route (type 3), used to build the BUM flooding table.
	RouteTypeInclusiveMulticast RouteType = 3
	// RouteTypeIPPrefix is the IP Prefix route (type 5, RFC 9136).
	RouteTypeIPPrefix RouteType = 5
)

// Short aliases used throughout examples and by callers that prefer the
// numbering used in the RFCs.
const (
	TypeEthernetAD = RouteTypeEthernetAutoDiscovery
	TypeMACIP      = RouteTypeMACIPAdvertisement
	TypeIMET       = RouteTypeInclusiveMulticast
	TypeIPPrefix   = RouteTypeIPPrefix

	Type1 = RouteTypeEthernetAutoDiscovery
	Type2 = RouteTypeMACIPAdvertisement
	Type3 = RouteTypeInclusiveMulticast
	Type5 = RouteTypeIPPrefix

	RouteType1 = RouteTypeEthernetAutoDiscovery
	RouteType2 = RouteTypeMACIPAdvertisement
	RouteType3 = RouteTypeInclusiveMulticast
	RouteType5 = RouteTypeIPPrefix
)

// Ethernet tag values with special meaning in EVPN.
const (
	// PerESEthernetTag identifies a per-ES Ethernet A-D route.
	PerESEthernetTag uint32 = 0
	// MassWithdrawEthernetTag identifies an Ethernet A-D mass-withdraw route.
	MassWithdrawEthernetTag uint32 = 0xffffffff
)

func (t RouteType) String() string {
	switch t {
	case RouteTypeEthernetAutoDiscovery:
		return "ethernet-ad"
	case RouteTypeMACIPAdvertisement:
		return "mac-ip"
	case RouteTypeInclusiveMulticast:
		return "inclusive-multicast"
	case RouteTypeIPPrefix:
		return "ip-prefix"
	default:
		return fmt.Sprintf("type-%d", uint8(t))
	}
}

// Route is a decoded EVPN route. Field use depends on Type:
//
//	Type 1: RD, ESI, EthTag, Label/VNI
//	Type 2: RD, ESI, EthTag, MAC, optional IP, VNI, Mobility
//	Type 3: RD, EthTag, Origin, VNI
//	Type 5: RD, ESI, EthTag, Prefix, GatewayIP, VNI
//
// Origin is the advertising VTEP (normally the BGP next hop). NextHop is an
// optional alias: when Origin is empty, NextHop is used.
type Route struct {
	Type      RouteType    `json:"type"`
	RD        RD           `json:"rd"`
	ESI       ESI          `json:"esi"`
	EthTag    uint32       `json:"eth_tag"`
	MAC       MAC          `json:"mac"`
	IP        netip.Addr   `json:"ip,omitempty"`
	Prefix    netip.Prefix `json:"prefix,omitempty"`
	GatewayIP netip.Addr   `json:"gateway_ip,omitempty"`
	VNI       uint32       `json:"vni,omitempty"`
	Label     uint32       `json:"label,omitempty"`
	Mobility  MACMobility  `json:"mobility,omitempty"`
	Origin    netip.Addr   `json:"origin"`
	NextHop   netip.Addr   `json:"next_hop,omitempty"`
	Local     bool         `json:"local,omitempty"`
}

// NewADRoute builds an Ethernet A-D route.
func NewADRoute(origin netip.Addr, esi ESI, ethTag, vni uint32) Route {
	return Route{
		Type:    RouteTypeEthernetAutoDiscovery,
		ESI:     esi,
		EthTag:  ethTag,
		VNI:     vni,
		Label:   vni,
		Origin:  normalizeAddr(origin),
		NextHop: normalizeAddr(origin),
	}
}

// NewEthernetADRoute is an alias for NewADRoute.
func NewEthernetADRoute(origin netip.Addr, esi ESI, ethTag, vni uint32) Route {
	return NewADRoute(origin, esi, ethTag, vni)
}

// NewMACRoute builds a MAC/IP Advertisement route.
func NewMACRoute(origin netip.Addr, ethTag uint32, mac MAC, vni uint32) Route {
	return Route{
		Type:    RouteTypeMACIPAdvertisement,
		EthTag:  ethTag,
		MAC:     mac,
		VNI:     vni,
		Label:   vni,
		Origin:  normalizeAddr(origin),
		NextHop: normalizeAddr(origin),
	}
}

// NewMACIPRoute is an alias for NewMACRoute.
func NewMACIPRoute(origin netip.Addr, ethTag uint32, mac MAC, vni uint32) Route {
	return NewMACRoute(origin, ethTag, mac, vni)
}

// NewIMETRoute builds an Inclusive Multicast Ethernet Tag route.
func NewIMETRoute(origin netip.Addr, ethTag, vni uint32) Route {
	return Route{
		Type:    RouteTypeInclusiveMulticast,
		EthTag:  ethTag,
		VNI:     vni,
		Label:   vni,
		Origin:  normalizeAddr(origin),
		NextHop: normalizeAddr(origin),
	}
}

// NewInclusiveMulticastRoute is an alias for NewIMETRoute.
func NewInclusiveMulticastRoute(origin netip.Addr, ethTag, vni uint32) Route {
	return NewIMETRoute(origin, ethTag, vni)
}

// NewIPPrefixRoute builds a type-5 IP Prefix route.
func NewIPPrefixRoute(origin netip.Addr, prefix netip.Prefix, gateway netip.Addr, vni uint32) Route {
	return Route{
		Type:      RouteTypeIPPrefix,
		Prefix:    PrefixOf(prefix),
		GatewayIP: normalizeAddr(gateway),
		VNI:       vni,
		Label:     vni,
		Origin:    normalizeAddr(origin),
		NextHop:   normalizeAddr(origin),
	}
}

// Clone returns a copy of the route.
func (r Route) Clone() Route { return r }

// EthernetTagID returns the Ethernet Tag ID (EVI/VLAN) of the route.
func (r Route) EthernetTagID() uint32 { return r.EthTag }

// EffectiveVNI returns VNI, falling back to the encoded label when a caller
// populated only the wire-format label field.
func (r Route) EffectiveVNI() uint32 {
	if r.VNI != 0 {
		return r.VNI
	}
	return r.Label
}

// AdvertisingVTEP returns the normalized origin address, falling back to
// NextHop when Origin was not populated.
func (r Route) AdvertisingVTEP() netip.Addr {
	if r.Origin.IsValid() {
		return normalizeAddr(r.Origin)
	}
	return normalizeAddr(r.NextHop)
}

// IsMassWithdraw reports whether this is the RFC 7432 type-1 mass-withdraw
// signal (Ethernet Tag ID 0xffffffff).
func (r Route) IsMassWithdraw() bool {
	return r.Type == RouteTypeEthernetAutoDiscovery && r.EthTag == MassWithdrawEthernetTag
}

// normalizeFields validates and fills in fields that are independent of the
// advertising VTEP. It is shared by control-plane normalization and the wire
// encoder: type 1/2/5 NLRIs do not carry an origin, so a bare NLRI can be
// encoded without one.
func (r Route) normalizeFields() (Route, error) {
	if r.Origin.IsValid() {
		r.Origin = normalizeAddr(r.Origin)
	}
	if r.NextHop.IsValid() {
		r.NextHop = normalizeAddr(r.NextHop)
	}
	if r.IP.IsValid() {
		r.IP = normalizeAddr(r.IP)
	} else {
		r.IP = netip.Addr{}
	}
	if r.GatewayIP.IsValid() {
		r.GatewayIP = normalizeAddr(r.GatewayIP)
	}
	if r.Prefix.IsValid() {
		r.Prefix = PrefixOf(r.Prefix)
	} else {
		r.Prefix = netip.Prefix{}
	}
	if r.VNI == 0 && r.Label != 0 {
		r.VNI = r.Label
	}
	if r.Label == 0 && r.VNI != 0 {
		r.Label = r.VNI
	}
	if r.VNI > 0xffffff {
		return Route{}, fmt.Errorf("%w: VNI %d exceeds 24 bits", ErrInvalidRoute, r.VNI)
	}
	if r.Mobility.Seq > 0 || r.Mobility.Sticky {
		r.Mobility.Present = true
	}

	switch r.Type {
	case RouteTypeEthernetAutoDiscovery:
		if r.EthTag == MassWithdrawEthernetTag && r.ESI.IsZero() {
			return Route{}, fmt.Errorf("%w: mass-withdraw route requires a non-zero ESI", ErrInvalidRoute)
		}
		if r.EthTag == PerESEthernetTag && r.ESI.IsZero() {
			return Route{}, fmt.Errorf("%w: per-ES A-D route requires a non-zero ESI", ErrInvalidRoute)
		}
	case RouteTypeMACIPAdvertisement:
		if r.MAC.IsZero() {
			return Route{}, fmt.Errorf("%w: MAC/IP route requires a MAC", ErrInvalidRoute)
		}
	case RouteTypeInclusiveMulticast:
		// Origin is the only mandatory field, already checked above.
	case RouteTypeIPPrefix:
		if !r.Prefix.IsValid() {
			return Route{}, fmt.Errorf("%w: type-5 route requires an IP prefix", ErrInvalidRoute)
		}
	default:
		return Route{}, fmt.Errorf("%w: %d", ErrUnsupportedRouteType, uint8(r.Type))
	}
	return r, nil
}

// Normalize validates the route for control-plane use and fills in derived
// fields. It mutates r and returns the normalized value.
func (r Route) Normalize() (Route, error) {
	r, err := r.normalizeFields()
	if err != nil {
		return Route{}, err
	}
	origin := r.AdvertisingVTEP()
	if !origin.IsValid() {
		return Route{}, fmt.Errorf("%w: missing origin VTEP", ErrInvalidRoute)
	}
	r.Origin = origin
	if !r.NextHop.IsValid() {
		r.NextHop = origin
	}
	return r, nil
}

// Validate reports whether the route's NLRI fields are sufficiently
// specified. Control-plane insertion additionally requires an origin VTEP;
// see Normalize.
func (r Route) Validate() error {
	_, err := r.normalizeFields()
	return err
}

// Key returns the fields that uniquely identify the route in a RIB. RD and
// next-hop metadata are intentionally excluded so that withdrawals are
// forgiving of callers that do not populate them.
func (r Route) Key() RouteKey {
	return RouteKey{
		Type:   r.Type,
		Origin: r.AdvertisingVTEP(),
		ESI:    r.ESI,
		EthTag: r.EthTag,
		MAC:    r.MAC,
		IP:     normalizeAddr(r.IP),
		Prefix: PrefixOf(r.Prefix),
	}
}

// RouteKey is a comparable route identity.
type RouteKey struct {
	Type   RouteType    `json:"type"`
	Origin netip.Addr   `json:"origin"`
	ESI    ESI          `json:"esi"`
	EthTag uint32       `json:"eth_tag"`
	MAC    MAC          `json:"mac"`
	IP     netip.Addr   `json:"ip,omitempty"`
	Prefix netip.Prefix `json:"prefix,omitempty"`
}

func (r Route) String() string {
	parts := []string{
		"type=" + fmt.Sprint(uint8(r.Type)) + "(" + r.Type.String() + ")",
		"origin=" + r.AdvertisingVTEP().String(),
	}
	if !r.ESI.IsZero() {
		parts = append(parts, "esi="+r.ESI.String())
	}
	parts = append(parts, fmt.Sprintf("tag=%d", r.EthTag))
	switch r.Type {
	case RouteTypeMACIPAdvertisement:
		parts = append(parts, "mac="+r.MAC.String())
		if r.IP.IsValid() {
			parts = append(parts, "ip="+r.IP.String())
		}
	case RouteTypeIPPrefix:
		parts = append(parts, "prefix="+r.Prefix.String())
		if r.GatewayIP.IsValid() {
			parts = append(parts, "gw="+r.GatewayIP.String())
		}
	}
	if vni := r.EffectiveVNI(); vni != 0 {
		parts = append(parts, fmt.Sprintf("vni=%d", vni))
	}
	if r.Mobility.Present || r.Mobility.Sticky {
		parts = append(parts, "mobility="+r.Mobility.String())
	}
	if r.Local {
		parts = append(parts, "local")
	}
	return strings.Join(parts, " ")
}
