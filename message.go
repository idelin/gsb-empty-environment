package ldapguard

import (
	"fmt"
	"math"
)

// Message is a decoded LDAPMessage envelope (RFC 4511 4.1.1).
type Message struct {
	MessageID int64
	Op        ProtocolOp
	Controls  []Control
}

// ProtocolOp is the LDAPMessage protocolOp CHOICE. Concrete types
// implemented by this package are *BindRequest, *SearchRequest and RawOp.
type ProtocolOp interface {
	protocolOp()
}

// RawOp is a protocol operation this package does not decode in depth.
// Value holds the operation's raw content octets.
type RawOp struct {
	Class byte
	Tag   int
	Value []byte
}

func (*RawOp) protocolOp() {}

// Control is an LDAPv3 control (RFC 4511 4.1.11).
type Control struct {
	Type        string
	Criticality bool
	Value       []byte
	HasValue    bool
}

// ParseMessage decodes one complete LDAPMessage using DefaultLimits. The
// input must contain exactly one message; trailing bytes are rejected.
func ParseMessage(data []byte) (*Message, error) {
	return ParseMessageWithLimits(data, DefaultLimits())
}

// ParseMessageWithLimits decodes one complete LDAPMessage enforcing lim.
func ParseMessageWithLimits(data []byte, lim Limits) (*Message, error) {
	lim = lim.withDefaults()
	if len(data) > lim.MaxMessageSize {
		return nil, ErrMessageTooLarge
	}
	top, rest, err := readTLV(data)
	if err != nil {
		return nil, err
	}
	if len(rest) != 0 {
		return nil, fmt.Errorf("%w: %d smuggled byte(s)", ErrTrailingBytes, len(rest))
	}
	if err := top.expect(ClassUniversal, tagSequence, "LDAPMessage SEQUENCE"); err != nil {
		return nil, err
	}
	if !top.Constructed {
		return nil, fmt.Errorf("%w: LDAPMessage SEQUENCE not constructed", ErrMalformed)
	}

	body := top.Value
	midTLV, err := readChild(&body, 1, &lim)
	if err != nil {
		return nil, err
	}
	if err := midTLV.expect(ClassUniversal, tagInteger, "messageID INTEGER"); err != nil {
		return nil, err
	}
	mid, err := decodeInteger(midTLV.Value)
	if err != nil {
		return nil, err
	}
	if mid < 0 || mid > math.MaxInt32 {
		return nil, fmt.Errorf("%w: messageID %d out of range", ErrMalformed, mid)
	}

	opTLV, err := readChild(&body, 1, &lim)
	if err != nil {
		return nil, err
	}
	op, err := parseProtocolOp(opTLV, &lim)
	if err != nil {
		return nil, err
	}

	msg := &Message{MessageID: mid, Op: op}
	if len(body) > 0 {
		ctrlTLV, err := readChild(&body, 1, &lim)
		if err != nil {
			return nil, err
		}
		if err := ctrlTLV.expect(ClassContext, 0, "controls [0]"); err != nil {
			return nil, err
		}
		controls, err := parseControls(ctrlTLV, &lim)
		if err != nil {
			return nil, err
		}
		msg.Controls = controls
	}
	if len(body) != 0 {
		return nil, fmt.Errorf("%w: unexpected trailing elements inside LDAPMessage", ErrMalformed)
	}
	return msg, nil
}

func parseProtocolOp(t TLV, lim *Limits) (ProtocolOp, error) {
	if t.Class == ClassApplication {
		switch t.Tag {
		case 0:
			return parseBindRequest(t, lim)
		case 3:
			return parseSearchRequest(t, lim)
		}
	}
	return &RawOp{Class: t.Class, Tag: t.Tag, Value: t.Value}, nil
}

func parseControls(t TLV, lim *Limits) ([]Control, error) {
	body := t.Value
	var controls []Control
	for len(body) > 0 {
		c, err := readChild(&body, 2, lim)
		if err != nil {
			return nil, err
		}
		if err := c.expect(ClassUniversal, tagSequence, "Control SEQUENCE"); err != nil {
			return nil, err
		}
		cbody := c.Value
		oidTLV, err := readChild(&cbody, 3, lim)
		if err != nil {
			return nil, err
		}
		if err := oidTLV.expect(ClassUniversal, tagOctetString, "controlType OCTET STRING"); err != nil {
			return nil, err
		}
		ctl := Control{Type: string(oidTLV.Value)}
		if len(cbody) > 0 {
			next, err := readChild(&cbody, 3, lim)
			if err != nil {
				return nil, err
			}
			if next.Class == ClassUniversal && next.Tag == tagBoolean {
				crit, err := decodeBoolean(next.Value)
				if err != nil {
					return nil, err
				}
				ctl.Criticality = crit
				if len(cbody) > 0 {
					next, err = readChild(&cbody, 3, lim)
					if err != nil {
						return nil, err
					}
				} else {
					next = TLV{Class: 0xff}
				}
			}
			if next.Class == ClassUniversal && next.Tag == tagOctetString {
				ctl.Value = next.Value
				ctl.HasValue = true
			} else if next.Class != 0xff {
				return nil, fmt.Errorf("%w: unexpected Control field class %d tag %d",
					ErrMalformed, next.Class, next.Tag)
			}
		}
		if len(cbody) != 0 {
			return nil, fmt.Errorf("%w: trailing elements inside Control", ErrMalformed)
		}
		controls = append(controls, ctl)
	}
	return controls, nil
}
