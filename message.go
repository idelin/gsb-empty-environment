package dhcpv6

import (
	"encoding/binary"
	"fmt"
)

type Option struct {
	Code OptionCode
	Data []byte
}

type Options []Option

func NewOption(code OptionCode, data []byte) Option {
	payload := make([]byte, len(data))
	copy(payload, data)
	return Option{Code: code, Data: payload}
}

func (o Option) MarshalBinary() ([]byte, error) {
	if len(o.Data) > 0xffff {
		return nil, fmt.Errorf("%w: option %s payload is too long", ErrInvalidOption, o.Code)
	}
	out := make([]byte, 4+len(o.Data))
	binary.BigEndian.PutUint16(out[0:2], uint16(o.Code))
	binary.BigEndian.PutUint16(out[2:4], uint16(len(o.Data)))
	copy(out[4:], o.Data)
	return out, nil
}

func (o *Option) UnmarshalBinary(data []byte) error {
	if len(data) < 4 {
		return fmt.Errorf("%w: truncated option header", ErrInvalidOption)
	}
	length := int(binary.BigEndian.Uint16(data[2:4]))
	if len(data) != 4+length {
		return fmt.Errorf("%w: option %s length is %d, got %d", ErrInvalidOption, OptionCode(binary.BigEndian.Uint16(data[0:2])), length, len(data)-4)
	}
	o.Code = OptionCode(binary.BigEndian.Uint16(data[0:2]))
	o.Data = append(o.Data[:0], data[4:]...)
	return nil
}

func (o Options) Get(code OptionCode) (Option, bool) {
	for _, option := range o {
		if option.Code == code {
			return option, true
		}
	}
	return Option{}, false
}

func (o Options) GetAll(code OptionCode) []Option {
	var out []Option
	for _, option := range o {
		if option.Code == code {
			out = append(out, option)
		}
	}
	return out
}

func (o Options) Has(code OptionCode) bool {
	_, ok := o.Get(code)
	return ok
}

func (o *Options) Add(option Option) {
	*o = append(*o, option)
}

func (o *Options) AddCode(code OptionCode, data []byte) {
	*o = append(*o, NewOption(code, data))
}

func (o Options) MarshalBinary() ([]byte, error) {
	var size int
	for _, option := range o {
		if len(option.Data) > 0xffff {
			return nil, fmt.Errorf("%w: option %s payload is too long", ErrInvalidOption, option.Code)
		}
		size += 4 + len(option.Data)
	}
	out := make([]byte, 0, size)
	for _, option := range o {
		buf, err := option.MarshalBinary()
		if err != nil {
			return nil, err
		}
		out = append(out, buf...)
	}
	return out, nil
}

func ParseOptions(data []byte) (Options, error) {
	var options Options
	for len(data) > 0 {
		if len(data) < 4 {
			return nil, fmt.Errorf("%w: truncated option header", ErrInvalidOption)
		}
		length := int(binary.BigEndian.Uint16(data[2:4]))
		if length > len(data)-4 {
			return nil, fmt.Errorf("%w: option payload length %d exceeds remaining %d", ErrInvalidOption, length, len(data)-4)
		}
		options = append(options, NewOption(OptionCode(binary.BigEndian.Uint16(data[0:2])), data[4:4+length]))
		data = data[4+length:]
	}
	return options, nil
}

type Message struct {
	Type          MessageType
	TransactionID TransactionID
	Options       Options
}

func NewMessage(messageType MessageType, transactionID TransactionID) *Message {
	return &Message{Type: messageType, TransactionID: transactionID}
}

func ParseMessage(data []byte) (*Message, error) {
	message := &Message{}
	if err := message.UnmarshalBinary(data); err != nil {
		return nil, err
	}
	return message, nil
}

func DecodeMessage(data []byte) (*Message, error) {
	return ParseMessage(data)
}

func EncodeMessage(message *Message) ([]byte, error) {
	if message == nil {
		return nil, fmt.Errorf("%w: nil message", ErrInvalidMessage)
	}
	return message.MarshalBinary()
}

func (m *Message) MarshalBinary() ([]byte, error) {
	if m == nil {
		return nil, fmt.Errorf("%w: nil message", ErrInvalidMessage)
	}
	if m.TransactionID > MaxTransactionID {
		return nil, fmt.Errorf("%w: transaction ID %#x exceeds 24 bits", ErrInvalidMessage, uint32(m.TransactionID))
	}
	options, err := m.Options.MarshalBinary()
	if err != nil {
		return nil, err
	}
	out := make([]byte, 4, 4+len(options))
	out[0] = byte(m.Type)
	out[1] = byte(uint32(m.TransactionID) >> 16)
	out[2] = byte(uint32(m.TransactionID) >> 8)
	out[3] = byte(uint32(m.TransactionID))
	return append(out, options...), nil
}

func (m *Message) UnmarshalBinary(data []byte) error {
	if m == nil {
		return fmt.Errorf("%w: nil message", ErrInvalidMessage)
	}
	if len(data) < 4 {
		return fmt.Errorf("%w: truncated DHCPv6 message header", ErrInvalidMessage)
	}
	if data[0] < byte(MessageSolicit) || data[0] > byte(MessageRelayRepl) {
		return fmt.Errorf("%w: unknown message type %d", ErrInvalidMessage, data[0])
	}
	options, err := ParseOptions(data[4:])
	if err != nil {
		return err
	}
	m.Type = MessageType(data[0])
	m.TransactionID = TransactionID(uint32(data[1])<<16 | uint32(data[2])<<8 | uint32(data[3]))
	m.Options = options
	return nil
}

func (m *Message) Option(code OptionCode) (Option, bool) {
	if m == nil {
		return Option{}, false
	}
	return m.Options.Get(code)
}

func (m *Message) ClientID() ([]byte, bool) {
	option, ok := m.Option(OptionClientID)
	if !ok {
		return nil, false
	}
	return append([]byte(nil), option.Data...), true
}

func (m *Message) ServerID() ([]byte, bool) {
	option, ok := m.Option(OptionServerID)
	if !ok {
		return nil, false
	}
	return append([]byte(nil), option.Data...), true
}

func (m *Message) HasRapidCommit() (bool, error) {
	if m == nil {
		return false, nil
	}
	options := m.Options.GetAll(OptionRapidCommit)
	if len(options) > 1 {
		return false, fmt.Errorf("%w: duplicate Rapid Commit options", ErrInvalidOption)
	}
	if len(options) == 0 {
		return false, nil
	}
	if len(options[0].Data) != 0 {
		return false, fmt.Errorf("%w: Rapid Commit option must be empty", ErrInvalidOption)
	}
	return true, nil
}

func NewClientIDOption(duid []byte) Option {
	return NewOption(OptionClientID, duid)
}

func NewServerIDOption(duid []byte) Option {
	return NewOption(OptionServerID, duid)
}

func NewRapidCommitOption() Option {
	return NewOption(OptionRapidCommit, nil)
}

func NewStatusOption(status Status) Option {
	data := make([]byte, 2+len(status.Message))
	binary.BigEndian.PutUint16(data[0:2], uint16(status.Code))
	copy(data[2:], status.Message)
	return NewOption(OptionStatusCode, data)
}

func ParseStatusOption(option Option) (Status, error) {
	if option.Code != OptionStatusCode {
		return Status{}, fmt.Errorf("%w: expected Status Code, got %s", ErrInvalidOption, option.Code)
	}
	return ParseStatus(option.Data)
}

func ParseStatus(data []byte) (Status, error) {
	if len(data) < 2 {
		return Status{}, fmt.Errorf("%w: truncated Status Code option", ErrInvalidOption)
	}
	return Status{
		Code:    StatusCode(binary.BigEndian.Uint16(data[0:2])),
		Message: string(data[2:]),
	}, nil
}

func singleOption(options Options, code OptionCode) (Option, bool, error) {
	matches := options.GetAll(code)
	switch len(matches) {
	case 0:
		return Option{}, false, nil
	case 1:
		return matches[0], true, nil
	default:
		return Option{}, false, fmt.Errorf("%w: duplicate %s options", ErrInvalidOption, code)
	}
}

func requireSingleOption(options Options, code OptionCode) (Option, error) {
	option, ok, err := singleOption(options, code)
	if err != nil {
		return Option{}, err
	}
	if !ok {
		return Option{}, fmt.Errorf("%w: missing %s option", ErrInvalidOption, code)
	}
	return option, nil
}

func checkNoOption(options Options, code OptionCode) error {
	if _, ok, err := singleOption(options, code); err != nil {
		return err
	} else if ok {
		return fmt.Errorf("%w: %s must not be present", ErrInvalidMessage, code)
	}
	return nil
}
