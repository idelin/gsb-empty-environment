package ospfv3

import "fmt"

// NewLSA builds and checksums a generic LSA from a raw body.  The length and
// checksum fields are filled in by the constructor.
func NewLSA(typ uint16, linkStateID uint32, advertisingRouter RouterID, sequence uint32, age uint16, body []byte) (*LSA, error) {
	if age > MaxAge {
		age = MaxAge
	}
	l := &LSA{
		Header: Header{
			Age:               age,
			Type:              typ,
			LinkStateID:       linkStateID,
			AdvertisingRouter: advertisingRouter,
			SequenceNumber:    sequence,
		},
		Body: append([]byte(nil), body...),
	}
	if err := l.Validate(); err != nil {
		return nil, err
	}
	if _, err := l.Marshal(); err != nil {
		return nil, err
	}
	return l, nil
}

// NewRouterLSA builds a single-fragment Router-LSA for advertisingRouter.
// The Link State ID is set to zero, the conventional ID of the first
// fragment.
func NewRouterLSA(advertisingRouter RouterID, sequence uint32, body *RouterLSA) (*LSA, error) {
	return NewRouterLSAFragment(advertisingRouter, 0, sequence, body)
}

// NewRouterLSAFragment builds a Router-LSA fragment with an explicit Link
// State ID.  OSPFv3 permits a router to originate several Router-LSAs for an
// area, distinguished by Link State ID and aggregated by Advertising Router
// during SPF.
func NewRouterLSAFragment(advertisingRouter RouterID, linkStateID uint32, sequence uint32, body *RouterLSA) (*LSA, error) {
	if body == nil {
		return nil, fmt.Errorf("%w: nil Router-LSA body", ErrMalformedLSA)
	}
	raw, err := body.MarshalBody()
	if err != nil {
		return nil, err
	}
	return NewLSA(LSATypeRouter, linkStateID, advertisingRouter, sequence, 0, raw)
}

// NewNetworkLSA builds a Network-LSA for the given Designated Router and DR
// interface ID.  The Network-LSA Link State ID is the DR's Interface ID.
func NewNetworkLSA(dr RouterID, drInterfaceID uint32, sequence uint32, body *NetworkLSA) (*LSA, error) {
	if body == nil {
		return nil, fmt.Errorf("%w: nil Network-LSA body", ErrMalformedLSA)
	}
	raw, err := body.MarshalBody()
	if err != nil {
		return nil, err
	}
	return NewLSA(LSATypeNetwork, drInterfaceID, dr, sequence, 0, raw)
}

// NewIntraAreaPrefixLSA builds an Intra-Area-Prefix-LSA.  RFC 5340 uses a
// Referenced Link State ID of 0 for Router-LSA references and the Designated
// Router's Interface ID for Network-LSA references.  The LSA's own Link State
// ID is taken from ReferenceLinkStateID so that one originator can advertise
// prefixes for several targets.
func NewIntraAreaPrefixLSA(advertisingRouter RouterID, sequence uint32, body *IntraAreaPrefixLSA) (*LSA, error) {
	if body == nil {
		return nil, fmt.Errorf("%w: nil Intra-Area-Prefix-LSA body", ErrMalformedLSA)
	}
	return NewIntraAreaPrefixLSAWithID(advertisingRouter, body.ReferenceLinkStateID, sequence, body)
}

// NewIntraAreaPrefixLSAWithID is NewIntraAreaPrefixLSA with an explicit LSA
// Link State ID.  This allows an originator to emit several Intra-Area-Prefix
// LSAs that would otherwise share a Link State ID.
func NewIntraAreaPrefixLSAWithID(advertisingRouter RouterID, linkStateID uint32, sequence uint32, body *IntraAreaPrefixLSA) (*LSA, error) {
	if body == nil {
		return nil, fmt.Errorf("%w: nil Intra-Area-Prefix-LSA body", ErrMalformedLSA)
	}
	raw, err := body.MarshalBody()
	if err != nil {
		return nil, err
	}
	return NewLSA(LSATypeIntraAreaPrefix, linkStateID, advertisingRouter, sequence, 0, raw)
}

// SetAge changes the LSA age, clamping it to MaxAge.
func (l *LSA) SetAge(age uint16) {
	if age > MaxAge {
		age = MaxAge
	}
	l.Age = age
}
