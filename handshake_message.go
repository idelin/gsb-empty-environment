package tls13

import "fmt"

// HandshakeType is a TLS 1.3 HandshakeType codepoint.
type HandshakeType uint8

const (
	HandshakeTypeClientHello         HandshakeType = 1
	HandshakeTypeServerHello         HandshakeType = 2
	HandshakeTypeNewSessionTicket    HandshakeType = 4
	HandshakeTypeEndOfEarlyData      HandshakeType = 5
	HandshakeTypeHelloRetryRequest   HandshakeType = 6
	HandshakeTypeEncryptedExtensions HandshakeType = 8
	HandshakeTypeCertificate         HandshakeType = 11
	HandshakeTypeCertificateRequest  HandshakeType = 13
	HandshakeTypeCertificateVerify   HandshakeType = 15
	HandshakeTypeFinished            HandshakeType = 20
	HandshakeTypeKeyUpdate           HandshakeType = 24
	HandshakeTypeMessageHash         HandshakeType = 254
)

const maxHandshakeBody = 1<<24 - 1

func (t HandshakeType) String() string {
	switch t {
	case HandshakeTypeClientHello:
		return "client_hello"
	case HandshakeTypeServerHello:
		return "server_hello"
	case HandshakeTypeNewSessionTicket:
		return "new_session_ticket"
	case HandshakeTypeEndOfEarlyData:
		return "end_of_early_data"
	case HandshakeTypeHelloRetryRequest:
		return "hello_retry_request"
	case HandshakeTypeEncryptedExtensions:
		return "encrypted_extensions"
	case HandshakeTypeCertificate:
		return "certificate"
	case HandshakeTypeCertificateRequest:
		return "certificate_request"
	case HandshakeTypeCertificateVerify:
		return "certificate_verify"
	case HandshakeTypeFinished:
		return "finished"
	case HandshakeTypeKeyUpdate:
		return "key_update"
	case HandshakeTypeMessageHash:
		return "message_hash"
	default:
		return fmt.Sprintf("HandshakeType(%d)", uint8(t))
	}
}

// HandshakeMessage is a decoded handshake message. Raw includes the 4-byte
// header and is the exact transcript input.
type HandshakeMessage struct {
	Type HandshakeType
	Body []byte
	Raw  []byte
}

// MarshalHandshakeMessage encodes a handshake message.
func MarshalHandshakeMessage(messageType HandshakeType, body []byte) []byte {
	if len(body) > maxHandshakeBody {
		panic("tls13: handshake body exceeds 24-bit length")
	}
	out := make([]byte, 4+len(body))
	out[0] = byte(messageType)
	out[1] = byte(len(body) >> 16)
	out[2] = byte(len(body) >> 8)
	out[3] = byte(len(body))
	copy(out[4:], body)
	return out
}

// ParseHandshakeMessage decodes exactly one complete handshake message.
func ParseHandshakeMessage(raw []byte) (HandshakeMessage, error) {
	if len(raw) < 4 {
		return HandshakeMessage{}, protocolError(AlertDecodeError, ErrDecodeError, "truncated handshake header")
	}
	bodyLen := int(raw[1])<<16 | int(raw[2])<<8 | int(raw[3])
	if bodyLen > maxHandshakeBody {
		return HandshakeMessage{}, protocolError(AlertDecodeError, ErrDecodeError, "handshake body is too large")
	}
	if len(raw) != 4+bodyLen {
		return HandshakeMessage{}, protocolError(AlertDecodeError, ErrDecodeError,
			"handshake has %d bytes, header declares %d", len(raw), 4+bodyLen)
	}
	return HandshakeMessage{
		Type: HandshakeType(raw[0]),
		Body: raw[4:],
		Raw:  raw,
	}, nil
}

// MarshalHandshakeHeader returns only the 4-byte handshake header.
func MarshalHandshakeHeader(messageType HandshakeType, bodyLen int) ([]byte, error) {
	if bodyLen < 0 || bodyLen > maxHandshakeBody {
		return nil, fmt.Errorf("%w: body length %d", ErrInvalidLength, bodyLen)
	}
	var out [4]byte
	out[0] = byte(messageType)
	out[1] = byte(bodyLen >> 16)
	out[2] = byte(bodyLen >> 8)
	out[3] = byte(bodyLen)
	return out[:], nil
}

func uint24(n int) []byte {
	return []byte{byte(n >> 16), byte(n >> 8), byte(n)}
}

func readUint24(b []byte) int {
	return int(b[0])<<16 | int(b[1])<<8 | int(b[2])
}

// HandshakeBuffer incrementally reassembles handshake messages from one or
// more handshake records, including messages fragmented across records.
type HandshakeBuffer struct {
	buf []byte
}

// Feed appends handshake-record bytes and returns every complete message.
func (b *HandshakeBuffer) Feed(data []byte) ([][]byte, error) {
	b.buf = append(b.buf, data...)
	var messages [][]byte
	for len(b.buf) >= 4 {
		bodyLen := readUint24(b.buf[1:4])
		if bodyLen > maxHandshakeBody {
			return nil, protocolError(AlertDecodeError, ErrHandshakeMessageTooLarge, "body length %d", bodyLen)
		}
		total := 4 + bodyLen
		if len(b.buf) < total {
			break
		}
		messages = append(messages, bytesCloneRef(b.buf[:total]))
		b.buf = b.buf[total:]
	}
	return messages, nil
}

// Pending returns a copy of unparsed bytes.
func (b *HandshakeBuffer) Pending() []byte {
	return cloneBytes(b.buf)
}

// Reset discards buffered bytes.
func (b *HandshakeBuffer) Reset() {
	b.buf = nil
}

func bytesCloneRef(b []byte) []byte {
	out := make([]byte, len(b))
	copy(out, b)
	return out
}
