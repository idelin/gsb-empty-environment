package radius

import (
	"errors"
	"net"
)

// RequestHandler authenticates and authorizes a decoded request and returns
// the response packet. The gateway signs the response and caches it.
type RequestHandler func(request *Packet) (*Packet, error)

// SecretResolver returns the shared secret for a client IP. Implementations
// can select per-NAS secrets from configuration or a database.
type SecretResolver func(clientIP string) ([]byte, error)

// Gateway wires strict decoding, mandatory authenticity checks, replay
// deduplication, business handling and response signing together.
type Gateway struct {
	Cache *ReplayCache

	// ResolveSecret selects the shared secret. If nil and StaticSecret is
	// non-empty, StaticSecret is used.
	ResolveSecret SecretResolver
	StaticSecret  []byte

	Handler RequestHandler

	// RequireMessageAuthenticator rejects Access-Requests without a valid
	// Type-80 HMAC-MD5. It defaults to true in NewGateway.
	RequireMessageAuthenticator bool

	// VerifyAccountingAuthenticator verifies RFC 2866 accounting request
	// checksums. It defaults to true in NewGateway.
	VerifyAccountingAuthenticator bool
}

// ErrNilGateway is returned by Gateway.HandlePacket on a nil gateway.
var ErrNilGateway = errors.New("radius: nil gateway")

// NewGateway creates a gateway with a default 60-second replay cache and
// mandatory request authentication.
func NewGateway(handler RequestHandler, secret []byte) *Gateway {
	return &Gateway{
		Cache: NewReplayCache(DefaultReplayTTL),
		ResolveSecret: func(string) ([]byte, error) {
			return append([]byte(nil), secret...), nil
		},
		Handler:                       handler,
		RequireMessageAuthenticator:   true,
		VerifyAccountingAuthenticator: true,
	}
}

// HandlePacket processes one UDP RADIUS datagram from clientIP. It returns
// the encoded response and replay=true when an identical request was seen
// inside the cache TTL and its cached response was reused.
func (g *Gateway) HandlePacket(clientIP string, data []byte) ([]byte, bool, error) {
	if g == nil {
		return nil, false, ErrNilGateway
	}
	if g.Handler == nil {
		return nil, false, errors.New("radius: gateway has no RequestHandler")
	}
	if g.Cache == nil {
		g.Cache = NewReplayCache(DefaultReplayTTL)
	}

	request, err := DecodePacket(data)
	if err != nil {
		return nil, false, err
	}

	secret, err := g.secretFor(clientIP)
	if err != nil {
		return nil, false, err
	}

	if g.RequireMessageAuthenticator && request.Code == CodeAccessRequest {
		if err := VerifyMessageAuthenticator(data, secret); err != nil {
			return nil, false, err
		}
	}
	if g.VerifyAccountingAuthenticator && request.Code == CodeAccountingRequest {
		if err := VerifyAccountingRequestAuthenticator(data, secret); err != nil {
			return nil, false, err
		}
	}

	key := NewKey(clientIP, request.Identifier)
	if cached, ok := g.Cache.Lookup(key, data); ok {
		return cached, true, nil
	}

	response, err := g.Handler(request)
	if err != nil {
		return nil, false, err
	}
	if response == nil {
		return nil, false, errors.New("radius: request handler returned nil response")
	}

	var responseBytes []byte
	switch request.Code {
	case CodeAccessRequest:
		responseBytes, err = SignResponse(response, request, secret)
	case CodeAccountingRequest:
		if response.Code == 0 {
			response.Code = CodeAccountingResponse
		}
		responseBytes, err = SignResponseAuthenticator(response, request, secret)
	default:
		responseBytes, err = EncodePacket(response)
	}
	if err != nil {
		return nil, false, err
	}

	g.Cache.Remember(key, data, responseBytes)
	return append([]byte(nil), responseBytes...), false, nil
}

func (g *Gateway) secretFor(clientIP string) ([]byte, error) {
	if g.ResolveSecret != nil {
		return g.ResolveSecret(clientIP)
	}
	if len(g.StaticSecret) > 0 {
		return append([]byte(nil), g.StaticSecret...), nil
	}
	return nil, ErrEmptySecret
}

// ClientIPFromAddr extracts the IP address from a UDP peer address.
func ClientIPFromAddr(address net.Addr) string {
	if udpAddress, ok := address.(*net.UDPAddr); ok && udpAddress.IP != nil {
		return udpAddress.IP.String()
	}
	if host, _, err := net.SplitHostPort(address.String()); err == nil {
		return NormalizeClientIP(host)
	}
	return address.String()
}
