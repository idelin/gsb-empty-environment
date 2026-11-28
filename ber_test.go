package ldapguard

import (
	"errors"
	"testing"
)

func TestParseValidBindMessage(t *testing.T) {
	data := buildBindMessage(1, 3, "cn=admin,dc=example,dc=com", simpleAuth("s3cret"))
	msg, err := ParseMessage(data)
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if msg.MessageID != 1 {
		t.Fatalf("MessageID = %d, want 1", msg.MessageID)
	}
	bind, ok := msg.Op.(*BindRequest)
	if !ok {
		t.Fatalf("Op type = %T, want *BindRequest", msg.Op)
	}
	if bind.Version != 3 || bind.Name != "cn=admin,dc=example,dc=com" || string(bind.Password) != "s3cret" {
		t.Fatalf("unexpected bind: %+v", bind)
	}
}

func TestRejectIndefiniteLength(t *testing.T) {
	// SEQUENCE, indefinite length, INTEGER 1, EOC.
	data := []byte{0x30, 0x80, 0x02, 0x01, 0x01, 0x00, 0x00}
	if _, err := ParseMessage(data); !errors.Is(err, ErrIndefiniteLength) {
		t.Fatalf("err = %v, want ErrIndefiniteLength", err)
	}
}

func TestRejectNonMinimalLength(t *testing.T) {
	tests := map[string][]byte{
		// Long form used for a length < 128.
		"long form for short length": {0x30, 0x81, 0x03, 0x02, 0x01, 0x01},
		// Leading zero octet in long-form length.
		"leading zero length octet": {0x30, 0x82, 0x00, 0x81, 0x02, 0x01, 0x01},
	}
	for name, data := range tests {
		t.Run(name, func(t *testing.T) {
			if _, err := ParseMessage(data); !errors.Is(err, ErrNonMinimalLength) {
				t.Fatalf("err = %v, want ErrNonMinimalLength", err)
			}
		})
	}
}

func TestRejectTruncated(t *testing.T) {
	// Declared content length 5 but only 3 content bytes present.
	data := []byte{0x30, 0x05, 0x02, 0x01, 0x01}
	if _, err := ParseMessage(data); !errors.Is(err, ErrTruncated) {
		t.Fatalf("err = %v, want ErrTruncated", err)
	}
}

func TestRejectTrailingSmuggledBytes(t *testing.T) {
	data := buildBindMessage(1, 3, "cn=a", simpleAuth("x"))
	data = append(data, 0x30, 0x03, 0x02, 0x01, 0x09) // smuggled second message
	if _, err := ParseMessage(data); !errors.Is(err, ErrTrailingBytes) {
		t.Fatalf("err = %v, want ErrTrailingBytes", err)
	}
}

func TestRejectNonMinimalInteger(t *testing.T) {
	// messageID encoded as 02 02 00 01 (redundant leading zero).
	data := []byte{0x30, 0x06, 0x02, 0x02, 0x00, 0x01, 0x42, 0x00}
	if _, err := ParseMessage(data); !errors.Is(err, ErrNonMinimalInteger) {
		t.Fatalf("err = %v, want ErrNonMinimalInteger", err)
	}
}

func TestRejectDeepFilterNesting(t *testing.T) {
	// 40 levels of nested and-filters around a present filter.
	filter := presentFilter("objectClass")
	for i := 0; i < 40; i++ {
		filter = andFilter(filter)
	}
	data := buildSearchMessage("dc=example,dc=com", filter)
	if _, err := ParseMessage(data); !errors.Is(err, ErrFilterTooDeep) && !errors.Is(err, ErrDepthLimit) {
		t.Fatalf("err = %v, want ErrFilterTooDeep or ErrDepthLimit", err)
	}
}

func TestRejectFilterNodeBomb(t *testing.T) {
	// A wide filter exceeding the node budget.
	lim := DefaultLimits()
	lim.MaxFilterNodes = 10
	var children [][]byte
	for i := 0; i < 20; i++ {
		children = append(children, presentFilter("objectClass"))
	}
	data := buildSearchMessage("dc=example,dc=com", andFilter(children...))
	if _, err := ParseMessageWithLimits(data, lim); !errors.Is(err, ErrFilterTooLarge) {
		t.Fatalf("err = %v, want ErrFilterTooLarge", err)
	}
}

func TestRejectOversizedMessage(t *testing.T) {
	lim := DefaultLimits()
	lim.MaxMessageSize = 8
	data := buildBindMessage(1, 3, "cn=admin", simpleAuth("password"))
	if _, err := ParseMessageWithLimits(data, lim); !errors.Is(err, ErrMessageTooLarge) {
		t.Fatalf("err = %v, want ErrMessageTooLarge", err)
	}
}

func TestParseMessageWithControls(t *testing.T) {
	control := encSeq(encOctet("1.3.6.1.4.1.4203.1.9.1.1"), encBool(true), encOctet("sync-cookie"))
	data := concat(
		buildSearchMessage("dc=example,dc=com", presentFilter("objectClass")),
	)
	// Rebuild with controls appended inside the top-level SEQUENCE.
	inner := concat(
		encInt(2),
		encApp(3,
			encOctet("dc=example,dc=com"),
			encEnum(ScopeWholeSubtree), encEnum(0), encInt(0), encInt(0), encBool(false),
			presentFilter("objectClass"),
			encSeq(),
		),
		encCtx(0, true, control),
	)
	data = encSeq(inner)
	msg, err := ParseMessage(data)
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if len(msg.Controls) != 1 {
		t.Fatalf("Controls = %d, want 1", len(msg.Controls))
	}
	c := msg.Controls[0]
	if c.Type != "1.3.6.1.4.1.4203.1.9.1.1" || !c.Criticality || string(c.Value) != "sync-cookie" {
		t.Fatalf("unexpected control: %+v", c)
	}
}

func TestRejectTrailingElementsInsideBind(t *testing.T) {
	// BindRequest with an extra smuggled element after authentication.
	inner := concat(
		encInt(1),
		encApp(0, encInt(3), encOctet("cn=a"), simpleAuth("x"), encOctet("smuggled")),
	)
	data := encSeq(inner)
	if _, err := ParseMessage(data); !errors.Is(err, ErrMalformed) {
		t.Fatalf("err = %v, want ErrMalformed", err)
	}
}
