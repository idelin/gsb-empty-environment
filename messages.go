package edhoc

import (
	"fmt"
)

// EADItem is one External Authorization Data item. Critical EAD labels are
// negative. HasValue distinguishes an absent optional value from an empty
// byte string.
type EADItem struct {
	Label    int64
	Value    []byte
	HasValue bool
	Raw      []byte
}

// NewEADItem constructs an EAD item with a byte-string value.
func NewEADItem(label int64, value []byte) EADItem {
	return EADItem{Label: label, Value: append([]byte(nil), value...), HasValue: true}
}

// NewEADItemWithoutValue constructs an EAD item with only a label.
func NewEADItemWithoutValue(label int64) EADItem {
	return EADItem{Label: label}
}

func encodeEADItem(item EADItem) ([]byte, error) {
	out := encodeCBORInt(item.Label)
	if item.HasValue {
		out = append(out, encodeCBORLength(2, uint64(len(item.Value)))...)
		out = append(out, item.Value...)
	}
	return out, nil
}

func parseEADItems(items []*Value) ([]EADItem, error) {
	var out []EADItem
	seen := make(map[int64]struct{})
	i := 0
	for i < len(items) {
		label := items[i]
		if label.Kind != CBORInt {
			return nil, fmt.Errorf("%w: EAD label must be an integer", ErrInvalidMessage)
		}
		if _, ok := seen[label.Int]; ok {
			return nil, fmt.Errorf("%w: duplicate EAD label %d", ErrInvalidMessage, label.Int)
		}
		seen[label.Int] = struct{}{}
		item := EADItem{Label: label.Int, Raw: append([]byte(nil), label.Raw...)}
		i++
		if i < len(items) && items[i].Kind == CBORBytes {
			item.Value = append([]byte(nil), items[i].Bytes...)
			item.HasValue = true
			item.Raw = append(item.Raw, items[i].Raw...)
			i++
		}
		out = append(out, item)
	}
	return out, nil
}

func enforceCriticalEAD(items []EADItem, policy *SuitePolicy) error {
	for _, item := range items {
		if item.Label < 0 && !policy.supportsCriticalEAD(item.Label) {
			return fmt.Errorf("%w: label %d", ErrCriticalEAD, item.Label)
		}
	}
	return nil
}

// Message1 is the parsed representation of EDHOC message_1.
type Message1 struct {
	Raw           []byte
	Method        int
	Suites        []int
	SelectedSuite int
	GX            []byte
	CI            ConnectionID
	EAD           []EADItem
}

// BuildMessage1 encodes a deterministic CBOR sequence. SUITES_I is encoded as
// one integer for a single suite, otherwise as a non-empty array whose last
// element is the selected suite.
func BuildMessage1(method int, suites []int, gx []byte, ci ConnectionID, ead []EADItem) ([]byte, error) {
	if method < 0 || method > 3 {
		return nil, fmt.Errorf("%w: method %d", ErrUnsupportedMethod, method)
	}
	if len(suites) == 0 {
		return nil, fmt.Errorf("%w: empty SUITES_I", ErrInvalidMessage)
	}
	seenSuites := make(map[int]struct{}, len(suites))
	for _, id := range suites {
		if id < -24 || id > 65535 {
			return nil, fmt.Errorf("%w: suite %d out of range", ErrUnsupportedSuite, id)
		}
		if _, ok := seenSuites[id]; ok {
			return nil, fmt.Errorf("%w: duplicate suite %d in SUITES_I", ErrInvalidMessage, id)
		}
		seenSuites[id] = struct{}{}
	}
	if !ci.IsSet() {
		return nil, fmt.Errorf("%w: unset C_I", ErrInvalidMessage)
	}
	if ci.kind == CBORInt && (ci.num < -24 || ci.num > 23) {
		return nil, fmt.Errorf("%w: C_I integer out of range", ErrInvalidMessage)
	}
	if ci.kind == CBORBytes && len(ci.bstr) > 16 {
		return nil, fmt.Errorf("%w: invalid C_I byte string length", ErrInvalidMessage)
	}
	if len(gx) == 0 {
		return nil, fmt.Errorf("%w: empty G_X", ErrInvalidMessage)
	}
	items := []*Value{
		IntValue(int64(method)),
		suitesValue(suites),
		BytesValue(gx),
	}
	if ci.kind == CBORInt {
		items = append(items, IntValue(ci.num))
	} else {
		items = append(items, BytesValue(ci.bstr))
	}
	seenEAD := make(map[int64]struct{}, len(ead))
	for _, item := range ead {
		if _, ok := seenEAD[item.Label]; ok {
			return nil, fmt.Errorf("%w: duplicate EAD label %d", ErrInvalidMessage, item.Label)
		}
		seenEAD[item.Label] = struct{}{}
		label, err := DecodeCBOR(encodeCBORInt(item.Label))
		if err != nil {
			return nil, err
		}
		items = append(items, label)
		if item.HasValue {
			items = append(items, BytesValue(item.Value))
		}
	}
	return EncodeCBORSequence(items...)
}

func suitesValue(suites []int) *Value {
	if len(suites) == 1 {
		return IntValue(int64(suites[0]))
	}
	values := make([]*Value, 0, len(suites))
	for _, id := range suites {
		values = append(values, IntValue(int64(id)))
	}
	return ArrayValue(values...)
}

// ParseMessage1 strictly parses message_1. Any non-canonical CBOR or trailing
// item is rejected by the CBOR sequence decoder.
func ParseMessage1(data []byte) (*Message1, error) {
	items, err := DecodeCBORSequence(data)
	if err != nil {
		return nil, err
	}
	if len(items) < 4 {
		return nil, fmt.Errorf("%w: message_1 requires at least four fields", ErrInvalidMessage)
	}
	if items[0].Kind != CBORInt || items[0].Int < 0 || items[0].Int > 3 {
		return nil, fmt.Errorf("%w: invalid METHOD", ErrUnsupportedMethod)
	}
	suites, err := parseSuites(items[1])
	if err != nil {
		return nil, err
	}
	if items[2].Kind != CBORBytes {
		return nil, fmt.Errorf("%w: G_X must be a byte string", ErrInvalidMessage)
	}
	ci, err := parseConnectionID(items[3])
	if err != nil {
		return nil, err
	}
	ead, err := parseEADItems(items[4:])
	if err != nil {
		return nil, err
	}
	return &Message1{
		Raw:           append([]byte(nil), data...),
		Method:        int(items[0].Int),
		Suites:        suites,
		SelectedSuite: suites[len(suites)-1],
		GX:            append([]byte(nil), items[2].Bytes...),
		CI:            ci,
		EAD:           ead,
	}, nil
}

func parseSuites(v *Value) ([]int, error) {
	if v == nil {
		return nil, fmt.Errorf("%w: missing SUITES_I", ErrInvalidMessage)
	}
	parseOne := func(v *Value) (int, error) {
		if v.Kind != CBORInt || v.Int < -24 || v.Int > 65535 {
			return 0, fmt.Errorf("%w: invalid suite identifier", ErrUnsupportedSuite)
		}
		return int(v.Int), nil
	}
	switch v.Kind {
	case CBORInt:
		id, err := parseOne(v)
		if err != nil {
			return nil, err
		}
		return []int{id}, nil
	case CBORArray:
		if len(v.Array) == 0 {
			return nil, fmt.Errorf("%w: SUITES_I array must not be empty", ErrInvalidMessage)
		}
		suites := make([]int, 0, len(v.Array))
		seen := make(map[int]struct{}, len(v.Array))
		for _, item := range v.Array {
			id, err := parseOne(item)
			if err != nil {
				return nil, err
			}
			if _, ok := seen[id]; ok {
				return nil, fmt.Errorf("%w: duplicate suite %d in SUITES_I", ErrInvalidMessage, id)
			}
			seen[id] = struct{}{}
			suites = append(suites, id)
		}
		return suites, nil
	default:
		return nil, fmt.Errorf("%w: SUITES_I must be int or array", ErrInvalidMessage)
	}
}

// Message2 is the parsed wire representation of message_2.
type Message2 struct {
	Raw         []byte
	Combined    []byte
	GY          []byte
	Ciphertext2 []byte
}

// BuildMessage2 encodes the RFC 9528 message_2 form: one byte string containing
// the concatenation G_Y || CIPHERTEXT_2.
func BuildMessage2(gy, ciphertext2 []byte) ([]byte, error) {
	if len(gy) == 0 || len(ciphertext2) == 0 {
		return nil, fmt.Errorf("%w: empty message_2 field", ErrInvalidMessage)
	}
	combined := make([]byte, 0, len(gy)+len(ciphertext2))
	combined = append(combined, gy...)
	combined = append(combined, ciphertext2...)
	return EncodeCBOR(BytesValue(combined))
}

// ParseMessage2 strictly parses message_2. gyLen is the selected suite's
// ephemeral public-key length. For compatibility with dispatchers that do not
// concatenate the two fields, a canonical two-byte-string sequence is also
// accepted.
func ParseMessage2(data []byte, gyLen ...int) (*Message2, error) {
	items, err := DecodeCBORSequence(data)
	if err != nil {
		return nil, err
	}
	if len(items) == 1 && items[0].Kind == CBORBytes {
		combined := append([]byte(nil), items[0].Bytes...)
		length := 0
		if len(gyLen) > 0 {
			length = gyLen[0]
		}
		if length <= 0 || length >= len(combined) {
			return nil, fmt.Errorf("%w: cannot split G_Y || CIPHERTEXT_2", ErrInvalidMessage)
		}
		return &Message2{
			Raw:         append([]byte(nil), data...),
			Combined:    combined,
			GY:          append([]byte(nil), combined[:length]...),
			Ciphertext2: append([]byte(nil), combined[length:]...),
		}, nil
	}
	if len(items) == 2 && items[0].Kind == CBORBytes && items[1].Kind == CBORBytes {
		return &Message2{
			Raw:         append([]byte(nil), data...),
			GY:          append([]byte(nil), items[0].Bytes...),
			Ciphertext2: append([]byte(nil), items[1].Bytes...),
		}, nil
	}
	return nil, fmt.Errorf("%w: malformed message_2", ErrInvalidMessage)
}

// BuildMessage3 encodes CIPHERTEXT_3 as a single CBOR item.
func BuildMessage3(ciphertext3 []byte) ([]byte, error) {
	if len(ciphertext3) == 0 {
		return nil, fmt.Errorf("%w: empty CIPHERTEXT_3", ErrInvalidMessage)
	}
	return EncodeCBOR(BytesValue(ciphertext3))
}

// ParseMessage3 strictly parses message_3.
func ParseMessage3(data []byte) ([]byte, error) {
	v, err := DecodeCBOR(data)
	if err != nil {
		return nil, err
	}
	if v.Kind != CBORBytes {
		return nil, fmt.Errorf("%w: message_3 must be CIPHERTEXT_3", ErrInvalidMessage)
	}
	return append([]byte(nil), v.Bytes...), nil
}

// BuildMessage4 encodes CIPHERTEXT_4 as a single CBOR item.
func BuildMessage4(ciphertext4 []byte) ([]byte, error) {
	if len(ciphertext4) == 0 {
		return nil, fmt.Errorf("%w: empty CIPHERTEXT_4", ErrInvalidMessage)
	}
	return EncodeCBOR(BytesValue(ciphertext4))
}

// ParseMessage4 strictly parses message_4.
func ParseMessage4(data []byte) ([]byte, error) {
	v, err := DecodeCBOR(data)
	if err != nil {
		return nil, err
	}
	if v.Kind != CBORBytes {
		return nil, fmt.Errorf("%w: message_4 must be CIPHERTEXT_4", ErrInvalidMessage)
	}
	return append([]byte(nil), v.Bytes...), nil
}

// ErrorMessage is an RFC 9528 EDHOC error message. On the wire it is a CBOR
// sequence of ERR_CODE followed by ERR_INFO.
type ErrorMessage struct {
	Code    int
	Text    string
	SuitesR []int
	Raw     []byte
}

// Marshal encodes the error message as a deterministic CBOR sequence.
func (e *ErrorMessage) Marshal() ([]byte, error) {
	if e == nil {
		return nil, fmt.Errorf("%w: nil error message", ErrInvalidMessage)
	}
	var info *Value
	switch e.Code {
	case EDHOCErrorWrongSuite:
		if len(e.SuitesR) == 0 {
			return nil, fmt.Errorf("%w: empty SUITES_R", ErrInvalidMessage)
		}
		info = suitesValue(e.SuitesR)
	case EDHOCErrorUnknownCredential:
		info = BoolValue(true)
	case EDHOCErrorUnspecified:
		if e.Text == "" {
			e.Text = "unspecified EDHOC error"
		}
		info = TextValue(e.Text)
	default:
		return nil, fmt.Errorf("%w: unknown EDHOC error code %d", ErrInvalidMessage, e.Code)
	}
	return EncodeCBORSequence(IntValue(int64(e.Code)), info)
}

// ParseErrorMessage parses both the RFC CBOR-sequence form and a canonical
// two-element array form. The latter is accepted for compatibility with
// constrained dispatchers that wrap messages.
func ParseErrorMessage(data []byte) (*ErrorMessage, error) {
	items, err := DecodeCBORSequence(data)
	if err != nil {
		return nil, err
	}
	if len(items) == 1 && items[0].Kind == CBORArray && len(items[0].Array) == 2 {
		items = items[0].Array
	}
	if len(items) != 2 || items[0].Kind != CBORInt {
		return nil, fmt.Errorf("%w: malformed EDHOC error message", ErrInvalidMessage)
	}
	msg := &ErrorMessage{Code: int(items[0].Int), Raw: append([]byte(nil), data...)}
	switch msg.Code {
	case EDHOCErrorWrongSuite:
		suites, err := parseSuites(items[1])
		if err != nil {
			return nil, err
		}
		msg.SuitesR = suites
	case EDHOCErrorUnspecified:
		if items[1].Kind != CBORText {
			return nil, fmt.Errorf("%w: error code 1 requires text ERR_INFO", ErrInvalidMessage)
		}
		msg.Text = items[1].Text
	case EDHOCErrorUnknownCredential:
		if items[1].Kind != CBORBool || !items[1].Bool {
			return nil, fmt.Errorf("%w: error code 3 requires true ERR_INFO", ErrInvalidMessage)
		}
	default:
		return nil, fmt.Errorf("%w: unknown EDHOC error code", ErrInvalidMessage)
	}
	return msg, nil
}

// IsErrorMessage reports whether a reply starts with an integer ERR_CODE.
func IsErrorMessage(data []byte) bool {
	v, err := DecodeCBOR(data)
	if err == nil {
		return v.Kind == CBORInt
	}
	items, err := DecodeCBORSequence(data)
	return err == nil && len(items) > 0 && items[0].Kind == CBORInt
}
