package amt

import (
	"errors"
	"net"
)

// QueryPayloadBuilder produces the encapsulated IGMPv3 or MLDv2 general
// query payload for a Request.
type QueryPayloadBuilder func(request *Packet, flow FiveTuple) ([]byte, error)

// RelayConfig configures the optional UDP relay front end.
type RelayConfig struct {
	// ListenAddress is the UDP listen address, for example ":2268".
	ListenAddress string
	// RelayAddress is advertised in Relay Advertisement messages.
	RelayAddress net.IP
	// Guard performs authentication and state policy.
	Guard *Guard
	// QueryPayload optionally overrides the built-in IGMPv3/MLDv2 query.
	QueryPayload QueryPayloadBuilder
	// OnError receives processing errors without terminating the receive loop.
	OnError func(error, FiveTuple)
}

// Relay is a minimal standard-library AMT relay UDP front end around Guard.
type Relay struct {
	cfg RelayConfig
}

// NewRelay creates a Relay.
func NewRelay(cfg RelayConfig) *Relay {
	if cfg.ListenAddress == "" {
		cfg.ListenAddress = ":" + itoa(AMTPort)
	}
	if cfg.Guard == nil {
		panic("amt: RelayConfig.Guard is required")
	}
	if cfg.QueryPayload == nil {
		cfg.QueryPayload = defaultQueryPayload
	}
	return &Relay{cfg: cfg}
}

// ListenAndServe listens on the configured UDP address and serves AMT
// datagrams until the connection returns a fatal error.
func (r *Relay) ListenAndServe() error {
	address, err := net.ResolveUDPAddr("udp", r.cfg.ListenAddress)
	if err != nil {
		return err
	}
	conn, err := net.ListenUDP("udp", address)
	if err != nil {
		return err
	}
	defer conn.Close()
	return r.Serve(conn)
}

// Serve reads datagrams from conn and writes AMT responses back to sources.
func (r *Relay) Serve(conn *net.UDPConn) error {
	buffer := make([]byte, 65535)
	for {
		n, source, err := conn.ReadFromUDP(buffer)
		if err != nil {
			return err
		}
		data := append([]byte(nil), buffer[:n]...)
		local, _ := conn.LocalAddr().(*net.UDPAddr)
		flow := UDPFlow(source, local)

		response, err := r.ProcessDatagram(data, flow)
		if err != nil {
			if r.cfg.OnError != nil {
				r.cfg.OnError(err, flow)
			}
			continue
		}
		if response == nil {
			continue
		}
		out, err := response.MarshalBinary()
		if err != nil {
			if r.cfg.OnError != nil {
				r.cfg.OnError(err, flow)
			}
			continue
		}
		if _, err := conn.WriteToUDP(out, source); err != nil {
			if r.cfg.OnError != nil {
				r.cfg.OnError(err, flow)
			}
		}
	}
}

// ProcessDatagram parses and processes one AMT datagram in the supplied outer
// flow. It returns the response Packet for Discovery and Request; Update and
// Teardown are authenticated and applied without an AMT response.
func (r *Relay) ProcessDatagram(data []byte, flow FiveTuple) (*Packet, error) {
	packet, err := ParsePacket(data)
	if err != nil {
		return nil, err
	}

	switch packet.Type {
	case TypeRelayDiscovery:
		if r.cfg.RelayAddress == nil {
			return nil, errors.New("amt: relay address is not configured")
		}
		return &Packet{
			Type:           TypeRelayAdvertisement,
			Version:        VersionAMT,
			DiscoveryNonce: packet.DiscoveryNonce,
			RelayAddress:   r.cfg.RelayAddress,
		}, nil

	case TypeRequest:
		payload, err := r.cfg.QueryPayload(packet, flow)
		if err != nil {
			return nil, err
		}
		if _, err := r.cfg.Guard.RegisterRequest(flow, packet.RequestNonce); err != nil {
			return nil, err
		}
		query, _, err := r.cfg.Guard.IssueQuery(flow, packet.RequestNonce, payload, QueryOptions{
			IncludeGatewayInfo: true,
		})
		return query, err

	case TypeMembershipUpdate:
		_, err := r.cfg.Guard.AcceptUpdate(data, flow)
		return nil, err

	case TypeTeardown:
		_, err := r.cfg.Guard.AcceptTeardown(data, flow)
		return nil, err

	case TypeMulticastData, TypeRelayAdvertisement, TypeMembershipQuery:
		// A relay receives Multicast Data from upstream/internal paths in a
		// full service; this security package validates the frame and leaves
		// forwarding to the embedding service.
		return nil, nil

	default:
		return nil, ErrUnknownType
	}
}

func defaultQueryPayload(request *Packet, flow FiveTuple) ([]byte, error) {
	source := rConfigRelaySource(flow)
	if request.RequestPFlag {
		return BuildMLDv2GeneralQuery(source, net.IPv6linklocalallnodes)
	}
	return BuildIGMPv3GeneralQuery(source, net.IPv4(224, 0, 0, 1))
}

func rConfigRelaySource(flow FiveTuple) net.IP {
	if flow.Destination.IP != nil && !flow.Destination.IP.IsUnspecified() {
		return flow.Destination.IP
	}
	if v4 := flow.Source.IP.To4(); v4 != nil {
		return net.IPv4(192, 0, 2, 1)
	}
	return net.IPv6loopback
}

func itoa(value int) string {
	if value == 0 {
		return "0"
	}
	var buf [16]byte
	i := len(buf)
	for value > 0 {
		i--
		buf[i] = byte('0' + value%10)
		value /= 10
	}
	return string(buf[i:])
}
