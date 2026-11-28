package flowspec

import (
	"encoding/binary"
	"math"
)

// Extended-community subtypes for Flow Spec actions (RFC 8955 §4.3).
const (
	ECTypeTrafficRate    = 0x8006
	ECTypeTrafficAction  = 0x8007
	ECTypeRedirect       = 0x8008
	ECTypeTrafficMarking = 0x8009
)

// Traffic-action flag bits inside the value field.
const (
	ActionTerminal          = 0x01
	ActionSample            = 0x02
	ActionRouteDisaggregate = 0x04
)

// ExtendedCommunity is one eight-octet transitive extended community as carried
// in the Flow Spec route. Type is the 16-bit type field and Value the trailing
// six octets.
type ExtendedCommunity struct {
	Type  uint16
	Value [6]byte
}

// Action is the resolved set of traffic actions for one rule.
type Action struct {
	// RateLimit is set when a traffic-rate community is present.
	RateLimit bool
	// RateBytesPerSec is the float32 rate. Zero combined with RateLimit means
	// discard (traffic-rate 0).
	RateBytesPerSec float32

	Terminal bool
	Sample   bool

	Redirect bool
	// RedirectVRF is the route-target value interpreted as a VRF identifier
	// (4-byte AS or IPv4 form encoded in the value).
	RedirectVRF [6]byte

	MarkDSCP bool
	DSCP     uint8

	// Conflicts lists resolution events where multiple communities of the same
	// kind carried incompatible values.
	Conflicts []Conflict
}

// Conflict records two colliding extended communities and which value won.
type Conflict struct {
	Kind    uint16
	Message string
}

// ParseActions resolves the rule's extended communities into an Action.
// Resolution policy is deterministic:
//
//   - traffic-rate: multiple rates keep the minimum (most conservative); a
//     zero rate immediately means discard.
//   - traffic-action: flag bits are unioned (OR).
//   - redirect: the first non-zero VRF wins; later distinct values conflict.
//   - traffic-marking: the last DSCP wins (most specific rewrite), earlier
//     distinct values are reported as conflicts.
func ParseActions(communities []ExtendedCommunity) (Action, error) {
	var act Action
	for i := range communities {
		ec := communities[i]
		switch ec.Type {
		case ECTypeTrafficRate:
			rate := math.Float32frombits(binary.BigEndian.Uint32(ec.Value[2:6]))
			switch {
			case !act.RateLimit:
				act.RateLimit = true
				act.RateBytesPerSec = rate
			case rate < act.RateBytesPerSec:
				if act.RateBytesPerSec != rate {
					act.Conflicts = append(act.Conflicts, Conflict{
						Kind:    ec.Type,
						Message: "multiple traffic-rate values; minimum selected",
					})
				}
				act.RateBytesPerSec = rate
			}
		case ECTypeTrafficAction:
			flags := ec.Value[5]
			act.Terminal = act.Terminal || flags&ActionTerminal != 0
			act.Sample = act.Sample || flags&ActionSample != 0
		case ECTypeRedirect:
			if isZeroValue(ec.Value) {
				continue
			}
			if !act.Redirect {
				act.Redirect = true
				act.RedirectVRF = ec.Value
			} else if act.RedirectVRF != ec.Value {
				act.Conflicts = append(act.Conflicts, Conflict{
					Kind:    ec.Type,
					Message: "multiple redirect VRFs; first value retained",
				})
			}
		case ECTypeTrafficMarking:
			dscp := ec.Value[5] & 0x3f
			if !act.MarkDSCP {
				act.MarkDSCP = true
				act.DSCP = dscp
			} else if act.DSCP != dscp {
				act.Conflicts = append(act.Conflicts, Conflict{
					Kind:    ec.Type,
					Message: "multiple DSCP rewrites; last value retained",
				})
				act.DSCP = dscp
			}
		default:
			// Unknown community types are ignored rather than failing parsing
			// so future vendor subtypes do not break the engine.
		}
	}
	return act, nil
}

// Discard reports whether the resolved action drops matched traffic, i.e. an
// explicit traffic-rate of zero.
func (a Action) Discard() bool {
	return a.RateLimit && a.RateBytesPerSec == 0
}

func isZeroValue(v [6]byte) bool {
	for _, b := range v {
		if b != 0 {
			return false
		}
	}
	return true
}

// TrafficRateEC builds a traffic-rate extended community (2-byte AS form,
// global-admin field zeroed as allowed by RFC 8955).
func TrafficRateEC(rate float32) ExtendedCommunity {
	var ec ExtendedCommunity
	ec.Type = ECTypeTrafficRate
	binary.BigEndian.PutUint32(ec.Value[2:6], math.Float32bits(rate))
	return ec
}

// TrafficActionEC builds a traffic-action extended community from flag bits
// such as ActionTerminal.
func TrafficActionEC(flags uint8) ExtendedCommunity {
	var ec ExtendedCommunity
	ec.Type = ECTypeTrafficAction
	ec.Value[5] = flags
	return ec
}

// RedirectEC builds a redirect extended community whose six value octets carry
// the route-target identifying the target VRF.
func RedirectEC(value [6]byte) ExtendedCommunity {
	return ExtendedCommunity{Type: ECTypeRedirect, Value: value}
}

// TrafficMarkingEC builds a traffic-marking extended community rewriting DSCP.
func TrafficMarkingEC(dscp uint8) ExtendedCommunity {
	var ec ExtendedCommunity
	ec.Type = ECTypeTrafficMarking
	ec.Value[5] = dscp & 0x3f
	return ec
}

// MarshalEC renders the eight wire octets of an extended community.
func (e ExtendedCommunity) MarshalEC() [8]byte {
	var out [8]byte
	binary.BigEndian.PutUint16(out[0:2], e.Type)
	copy(out[2:8], e.Value[:])
	return out
}

// UnmarshalEC parses eight wire octets into an ExtendedCommunity.
func UnmarshalEC(wire [8]byte) ExtendedCommunity {
	var ec ExtendedCommunity
	ec.Type = binary.BigEndian.Uint16(wire[0:2])
	copy(ec.Value[:], wire[2:8])
	return ec
}
