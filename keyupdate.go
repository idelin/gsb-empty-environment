package tls13

import "fmt"

// KeyUpdateRequest is the request_update field of a KeyUpdate message.
type KeyUpdateRequest uint8

const (
	UpdateNotRequested KeyUpdateRequest = 0
	UpdateRequested    KeyUpdateRequest = 1
)

func (r KeyUpdateRequest) String() string {
	switch r {
	case UpdateNotRequested:
		return "update_not_requested"
	case UpdateRequested:
		return "update_requested"
	default:
		return fmt.Sprintf("KeyUpdateRequest(%d)", uint8(r))
	}
}

func (r KeyUpdateRequest) valid() bool {
	return r == UpdateNotRequested || r == UpdateRequested
}

// MarshalKeyUpdate returns a complete KeyUpdate handshake message.
func MarshalKeyUpdate(request KeyUpdateRequest) ([]byte, error) {
	if !request.valid() {
		return nil, protocolError(AlertIllegalParameter, ErrInvalidKeyUpdate, "request_update=%d", request)
	}
	return MarshalHandshakeMessage(HandshakeTypeKeyUpdate, []byte{byte(request)}), nil
}

// ParseKeyUpdate parses a complete KeyUpdate handshake message.
func ParseKeyUpdate(msg []byte) (KeyUpdateRequest, error) {
	parsed, err := ParseHandshakeMessage(msg)
	if err != nil {
		return 0, err
	}
	if parsed.Type != HandshakeTypeKeyUpdate || len(parsed.Body) != 1 {
		return 0, protocolError(AlertUnexpectedMessage, ErrInvalidKeyUpdate, "expected a 1-byte KeyUpdate")
	}
	request := KeyUpdateRequest(parsed.Body[0])
	if !request.valid() {
		return 0, protocolError(AlertIllegalParameter, ErrInvalidKeyUpdate, "request_update=%d", request)
	}
	return request, nil
}
