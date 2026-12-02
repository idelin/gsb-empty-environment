package pcp

import (
	"encoding/binary"
	"errors"
	"fmt"
)

var (
	// ErrShortPacket indicates that a packet is shorter than the fixed header.
	ErrShortPacket = errors.New("pcp: packet is shorter than the 24-byte header")
	// ErrTruncatedPayload indicates that an opcode payload is incomplete.
	ErrTruncatedPayload = errors.New("pcp: truncated opcode-specific payload")
	// ErrTruncatedOption indicates that an option header or data is incomplete.
	ErrTruncatedOption = errors.New("pcp: truncated option")
	// ErrInvalidOptionLength indicates an option length outside its packet.
	ErrInvalidOptionLength = errors.New("pcp: invalid option length")
	// ErrMessageTooLarge indicates an encoded PCP datagram exceeds 1100 bytes.
	ErrMessageTooLarge = errors.New("pcp: encoded message exceeds 1100 bytes")
)

// DecodeError pairs a wire parsing failure with the PCP result code that
// a server should use in its error response.
type DecodeError struct {
	Code ResultCode
	Err  error
}

func (e *DecodeError) Error() string {
	if e.Err == nil {
		return fmt.Sprintf("pcp decode error: %s", e.Code)
	}
	return fmt.Sprintf("pcp decode error (%s): %v", e.Code, e.Err)
}

func (e *DecodeError) Unwrap() error {
	return e.Err
}

// Message is a decoded PCP request or response. The same MAP/PEER fields
// carry suggested external values in requests and assigned values in
// successful responses.
type Message struct {
	Version    uint8
	Response   bool
	Opcode     Opcode
	ResultCode ResultCode
	Lifetime   uint32
	EpochTime  uint32

	// ClientIP is the 128-bit Client IP Address in a request header.
	ClientIP Address

	// MAP/PEER opcode-specific fields.
	Nonce        Nonce
	Protocol     uint8
	InternalPort uint16
	ExternalPort uint16
	ExternalIP   Address
	RemotePort   uint16
	RemoteIP     Address

	Options []Option
}

// Clone returns a deep copy of the message and its option data.
func (m *Message) Clone() *Message {
	if m == nil {
		return nil
	}
	cloned := *m
	cloned.Options = cloneOptions(m.Options)
	return &cloned
}

// NewMapRequest builds a version-2 MAP request.
func NewMapRequest(clientIP Address, nonce Nonce, protocol uint8, internalPort, suggestedExternalPort uint16, lifetime uint32, options ...Option) *Message {
	return &Message{
		Version:      ProtocolVersion,
		Opcode:       OpMap,
		Lifetime:     lifetime,
		ClientIP:     clientIP,
		Nonce:        nonce,
		Protocol:     protocol,
		InternalPort: internalPort,
		ExternalPort: suggestedExternalPort,
		ExternalIP:   Address{10: 0xff, 11: 0xff},
		Options:      cloneOptions(options),
	}
}

// NewPeerRequest builds a version-2 PEER request.
func NewPeerRequest(clientIP Address, nonce Nonce, protocol uint8, internalPort, suggestedExternalPort, remotePort uint16, remoteIP Address, lifetime uint32, options ...Option) *Message {
	message := NewMapRequest(clientIP, nonce, protocol, internalPort, suggestedExternalPort, lifetime, options...)
	message.Opcode = OpPeer
	message.RemotePort = remotePort
	message.RemoteIP = remoteIP
	return message
}

// Encode serializes the message using RFC 6887 network byte order.
func (m Message) Encode() ([]byte, error) {
	version := m.Version
	if version == 0 {
		version = ProtocolVersion
	}

	out := make([]byte, HeaderSize)
	out[0] = version
	flags := byte(m.Opcode) & opcodeMask
	if m.Response {
		flags |= requestResponseBit
	}
	out[1] = flags

	if m.Response {
		out[2] = 0
		out[3] = byte(m.ResultCode)
		binary.BigEndian.PutUint32(out[4:8], m.Lifetime)
		binary.BigEndian.PutUint32(out[8:12], m.EpochTime)
		// Bytes 12:24 are the 96 reserved bits and remain zero.
	} else {
		binary.BigEndian.PutUint32(out[4:8], m.Lifetime)
		copy(out[8:HeaderSize], m.ClientIP[:])
		// Bytes 2:4 are the 16 reserved request bits and remain zero.
	}

	switch m.Opcode {
	case OpMap, OpPeer:
		payload := make([]byte, MapPayloadSize)
		copy(payload[0:12], m.Nonce[:])
		payload[12] = m.Protocol
		// payload[13:16] is reserved.
		binary.BigEndian.PutUint16(payload[16:18], m.InternalPort)
		binary.BigEndian.PutUint16(payload[18:20], m.ExternalPort)
		copy(payload[20:MapPayloadSize], m.ExternalIP[:])

		if m.Opcode == OpPeer {
			peerPayload := make([]byte, PeerPayloadSize)
			copy(peerPayload[:MapPayloadSize], payload)
			binary.BigEndian.PutUint16(peerPayload[MapPayloadSize:MapPayloadSize+2], m.RemotePort)
			// peerPayload[38:40] is reserved.
			copy(peerPayload[MapPayloadSize+4:PeerPayloadSize], m.RemoteIP[:])
			payload = peerPayload
		}
		out = append(out, payload...)
	case OpAnnounce:
		// ANNOUNCE has no opcode-specific fixed payload.
	default:
		// Unknown opcodes are encoded with the common header only; callers
		// needing raw opcode data can use Decode's preserved remainder.
	}

	optionsBytes, err := encodeOptions(m.Options)
	if err != nil {
		return nil, err
	}
	out = append(out, optionsBytes...)
	if len(out) > MaxMessageSize {
		return nil, fmt.Errorf("%w: %d octets", ErrMessageTooLarge, len(out))
	}
	return out, nil
}

func encodeOptions(options []Option) ([]byte, error) {
	var encoded []byte
	for _, option := range options {
		if len(option.Data) > 0xffff {
			return nil, fmt.Errorf("pcp: option %s data too long", option.Code)
		}
		dataLength := len(option.Data)
		wireLength := optionWireLength(dataLength)
		chunk := make([]byte, 0, wireLength)
		header := make([]byte, optionHeaderSize)
		codeByte := byte(option.Code) & opcodeMask
		if option.Optional {
			codeByte |= optionOptionalBit
		}
		header[0] = codeByte
		header[1] = 0
		binary.BigEndian.PutUint16(header[2:4], uint16(dataLength))
		chunk = append(chunk, header...)
		chunk = append(chunk, option.Data...)
		padding := wireLength - optionHeaderSize - dataLength
		for i := 0; i < padding; i++ {
			chunk = append(chunk, 0)
		}
		encoded = append(encoded, chunk...)
	}
	return encoded, nil
}

// Decode parses one PCP datagram. Structural truncation and malformed
// options are returned as errors; protocol version and opcode policy are
// left to the Server so error responses can use the current Epoch.
func Decode(data []byte) (*Message, error) {
	if len(data) < HeaderSize {
		return nil, &DecodeError{Code: ResultMalformedRequest, Err: ErrShortPacket}
	}

	message := &Message{Version: data[0]}
	flags := data[1]
	message.Response = flags&requestResponseBit != 0
	message.Opcode = Opcode(flags & opcodeMask)

	if message.Response {
		message.ResultCode = ResultCode(data[3])
		message.Lifetime = binary.BigEndian.Uint32(data[4:8])
		message.EpochTime = binary.BigEndian.Uint32(data[8:12])
	} else {
		message.Lifetime = binary.BigEndian.Uint32(data[4:8])
		copy(message.ClientIP[:], data[8:HeaderSize])
	}

	remainder := data[HeaderSize:]
	switch message.Opcode {
	case OpMap:
		if len(remainder) < MapPayloadSize {
			return nil, &DecodeError{Code: ResultMalformedRequest, Err: ErrTruncatedPayload}
		}
		decodeMapFields(message, remainder[:MapPayloadSize])
		options, err := decodeOptions(remainder[MapPayloadSize:])
		if err != nil {
			return nil, err
		}
		message.Options = options
	case OpPeer:
		if len(remainder) < PeerPayloadSize {
			return nil, &DecodeError{Code: ResultMalformedRequest, Err: ErrTruncatedPayload}
		}
		decodeMapFields(message, remainder[:MapPayloadSize])
		message.RemotePort = binary.BigEndian.Uint16(remainder[MapPayloadSize : MapPayloadSize+2])
		copy(message.RemoteIP[:], remainder[MapPayloadSize+4:PeerPayloadSize])
		options, err := decodeOptions(remainder[PeerPayloadSize:])
		if err != nil {
			return nil, err
		}
		message.Options = options
	case OpAnnounce:
		options, err := decodeOptions(remainder)
		if err != nil {
			return nil, err
		}
		message.Options = options
	default:
		// Unknown opcodes have opcode-specific layouts not known here.
	}

	return message, nil
}

func decodeMapFields(message *Message, payload []byte) {
	copy(message.Nonce[:], payload[0:12])
	message.Protocol = payload[12]
	message.InternalPort = binary.BigEndian.Uint16(payload[16:18])
	message.ExternalPort = binary.BigEndian.Uint16(payload[18:20])
	copy(message.ExternalIP[:], payload[20:MapPayloadSize])
}

func decodeOptions(data []byte) ([]Option, error) {
	var options []Option
	for len(data) > 0 {
		if len(data) < optionHeaderSize {
			return nil, &DecodeError{Code: ResultMalformedOption, Err: ErrTruncatedOption}
		}
		codeByte := data[0]
		dataLength := int(binary.BigEndian.Uint16(data[2:4]))
		if dataLength > len(data)-optionHeaderSize {
			return nil, &DecodeError{Code: ResultMalformedOption, Err: ErrInvalidOptionLength}
		}
		wireLength := optionWireLength(dataLength)
		if wireLength > len(data) {
			return nil, &DecodeError{Code: ResultMalformedOption, Err: ErrTruncatedOption}
		}

		option := Option{
			Code:     OptionCode(codeByte & opcodeMask),
			Optional: codeByte&optionOptionalBit != 0,
			Data:     append([]byte(nil), data[optionHeaderSize:optionHeaderSize+dataLength]...),
		}
		options = append(options, option)
		data = data[wireLength:]
	}
	return options, nil
}
