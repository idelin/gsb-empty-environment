package pcp

import (
	"errors"
	"net"
	"sync"
	"time"
)

// Config configures an in-memory PCP control-plane server.
type Config struct {
	// ExternalAddress is the CGNAT external IPv4/IPv6 address assigned to
	// successful mappings.
	ExternalAddress Address

	// Now supplies deterministic time in tests. A nil value uses time.Now.
	Now func() time.Time

	// MaxLifetime caps granted lifetimes. Zero means no cap.
	MaxLifetime uint32

	// PortStart is the first port scanned when a client suggests port zero
	// or requests a port that must be replaced without PREFER_FAILURE.
	PortStart uint16

	// ErrorLifetime is the recommended retry lifetime in error responses.
	ErrorLifetime uint32

	// SupportedProtocols is the set of IANA protocol numbers accepted. A
	// nil map accepts the built-in UDP/TCP/ICMP/wildcard set.
	SupportedProtocols map[uint8]bool
}

// DefaultConfig returns a test-friendly CGNAT configuration using the
// RFC 5737 documentation address 198.51.100.1.
func DefaultConfig() Config {
	return Config{
		ExternalAddress: AddressFromIP(net.ParseIP("198.51.100.1")),
		Now:             time.Now,
		MaxLifetime:     0,
		PortStart:       40000,
		ErrorLifetime:   30,
		SupportedProtocols: map[uint8]bool{
			0:  true, // wildcard protocol used by DMZ-style deletion
			1:  true, // ICMP
			6:  true, // TCP
			17: true, // UDP
		},
	}
}

// Server is the PCP control-plane engine. It owns the mapping table and
// epoch clock and is safe for concurrent HandlePacket calls.
type Server struct {
	config Config
	table  *Table
	epoch  *EpochClock
	mu     sync.Mutex
}

// NewServer creates a server with the supplied configuration.
func NewServer(config Config) *Server {
	if config.Now == nil {
		config.Now = time.Now
	}
	if config.ExternalAddress == (Address{}) {
		config.ExternalAddress = DefaultConfig().ExternalAddress
	}
	if config.PortStart == 0 {
		config.PortStart = 40000
	}
	if config.ErrorLifetime == 0 {
		config.ErrorLifetime = 30
	}
	if config.SupportedProtocols == nil {
		config.SupportedProtocols = DefaultConfig().SupportedProtocols
	}
	return &Server{
		config: config,
		table:  NewTableWithClock(config.Now),
		epoch:  NewEpochClockWithNow(config.Now),
	}
}

// Table returns the underlying mapping table.
func (s *Server) Table() *Table {
	return s.table
}

// Epoch returns the current server Epoch Time.
func (s *Server) Epoch() uint32 {
	return s.epoch.Current()
}

// Announce builds an unsolicited ANNOUNCE response for the current epoch.
func (s *Server) Announce() *Message {
	return &Message{
		Version:    ProtocolVersion,
		Response:   true,
		Opcode:     OpAnnounce,
		ResultCode: ResultSuccess,
		Lifetime:   0,
		EpochTime:  s.Epoch(),
	}
}

// Restart simulates a server reboot or mapping-state loss: the table is
// cleared, Epoch Time is reset to zero, and an ANNOUNCE response describing
// the new generation is returned.
func (s *Server) Restart() *Message {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.table.Clear()
	s.epoch.Reset()
	return s.Announce()
}

// HandlePacket decodes a wire datagram, processes it, and encodes the
// response. A nil response with nil error means the packet should not be
// answered (for example, a response delivered to a server).
func (s *Server) HandlePacket(packet []byte) ([]byte, error) {
	request, err := Decode(packet)
	if err != nil {
		response := s.errorResponseForPacket(packet, err)
		return response.Encode()
	}
	response := s.HandleMessage(request)
	if response == nil {
		return nil, nil
	}
	return response.Encode()
}

// HandleMessage processes a decoded PCP request and returns the response.
func (s *Server) HandleMessage(request *Message) *Message {
	if request == nil {
		return s.errorResponse(nil, ResultMalformedRequest)
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	version := request.Version
	if version == 0 {
		version = ProtocolVersion
	}
	if version != ProtocolVersion {
		return s.errorResponse(request, ResultUnsuppVersion)
	}
	if request.Response {
		return nil
	}

	switch request.Opcode {
	case OpAnnounce:
		return s.solicitedAnnounce(request)
	case OpMap, OpPeer:
		return s.handleMappingRequest(request)
	default:
		return s.errorResponse(request, ResultUnsuppOpcode)
	}
}

func (s *Server) solicitedAnnounce(request *Message) *Message {
	response := s.baseResponse(request, ResultSuccess)
	response.Lifetime = 0
	return response
}

type parsedOptions struct {
	preferFailure bool
	filters       []Filter
	internalAddr  Address
}

func (s *Server) parseMappingOptions(request *Message) (*parsedOptions, ResultCode) {
	parsed := &parsedOptions{internalAddr: request.ClientIP}
	preferCount := 0
	thirdPartyCount := 0

	for _, option := range request.Options {
		switch option.Code {
		case OptionThirdParty:
			thirdPartyCount++
			if thirdPartyCount > 1 || len(option.Data) != thirdPartyDataSize {
				return nil, ResultMalformedOption
			}
			address, _, err := ThirdPartyAddress([]Option{option})
			if err != nil {
				return nil, ResultMalformedOption
			}
			parsed.internalAddr = address

		case OptionPreferFailure:
			preferCount++
			if request.Opcode != OpMap || preferCount > 1 || len(option.Data) != preferFailureSize {
				return nil, ResultMalformedOption
			}
			parsed.preferFailure = true

		case OptionFilter:
			if request.Opcode != OpMap {
				return nil, ResultMalformedOption
			}
			filter, err := option.Filter()
			if err != nil {
				return nil, ResultMalformedOption
			}
			parsed.filters = append(parsed.filters, filter)

		default:
			if !option.Optional {
				return nil, ResultUnsuppOption
			}
		}
	}
	return parsed, ResultSuccess
}

func (s *Server) handleMappingRequest(request *Message) *Message {
	parsed, code := s.parseMappingOptions(request)
	if code != ResultSuccess {
		return s.errorResponse(request, code)
	}
	if !s.config.SupportedProtocols[request.Protocol] {
		return s.errorResponse(request, ResultUnsuppProtocol)
	}

	now := s.config.Now()
	s.table.Expire(now)

	if request.Lifetime == 0 {
		return s.handleDeletion(request, parsed.internalAddr)
	}
	return s.handleUpsert(request, parsed, now)
}

func (s *Server) handleDeletion(request *Message, internalAddr Address) *Message {
	if request.Protocol == 0 && request.InternalPort != 0 {
		return s.errorResponse(request, ResultMalformedRequest)
	}

	internalID := InternalKey{
		Address:      internalAddr,
		Protocol:     request.Protocol,
		InternalPort: request.InternalPort,
	}
	existing, found := s.table.FindInternal(internalID)
	if found && existing.Key.Nonce != request.Nonce {
		return s.errorResponse(request, ResultNotAuthorized)
	}
	if found {
		deleted, ok := s.table.Delete(existing.Key)
		if !ok {
			return s.errorResponse(request, ResultMalformedRequest)
		}
		response := s.successResponse(request, &deleted)
		response.Lifetime = 0
		response.Options = nil
		return response
	}

	response := s.baseResponse(request, ResultSuccess)
	response.Lifetime = 0
	echoMapFields(response, request)
	return response
}

func (s *Server) handleUpsert(request *Message, parsed *parsedOptions, now time.Time) *Message {
	key := Key{
		InternalAddr: parsed.internalAddr,
		Protocol:     request.Protocol,
		InternalPort: request.InternalPort,
		Nonce:        request.Nonce,
	}
	grantedLifetime := s.grantLifetime(request.Lifetime)

	if existing, ok := s.table.Get(key); ok {
		existing.Opcode = request.Opcode
		existing.RequestedLifetime = request.Lifetime
		existing.Lifetime = grantedLifetime
		existing.UpdatedAt = now
		existing.ExpiresAt = now.Add(time.Duration(grantedLifetime) * time.Second)
		existing.Filters = parsed.filters
		existing.PreferFailure = parsed.preferFailure
		existing.RemoteAddr = request.RemoteIP
		existing.RemotePort = request.RemotePort
		s.table.Upsert(&existing)
		return s.successResponse(request, &existing)
	}

	if owner, ok := s.table.FindInternal(key.InternalKey()); ok && owner.Key.Nonce != request.Nonce {
		return s.errorResponse(request, ResultNotAuthorized)
	}

	externalAddr := s.config.ExternalAddress
	assignedPort, code := s.assignExternalPort(request, externalAddr, parsed.preferFailure)
	if code != ResultSuccess {
		return s.errorResponse(request, code)
	}

	mapping := &Mapping{
		Key:               key,
		Opcode:            request.Opcode,
		ExternalAddr:      externalAddr,
		ExternalPort:      assignedPort,
		RemoteAddr:        request.RemoteIP,
		RemotePort:        request.RemotePort,
		Filters:           parsed.filters,
		PreferFailure:     parsed.preferFailure,
		RequestedLifetime: request.Lifetime,
		Lifetime:          grantedLifetime,
		CreatedAt:         now,
		UpdatedAt:         now,
		ExpiresAt:         now.Add(time.Duration(grantedLifetime) * time.Second),
	}
	s.table.Upsert(mapping)
	return s.successResponse(request, mapping)
}

func (s *Server) grantLifetime(requested uint32) uint32 {
	if s.config.MaxLifetime > 0 && requested > s.config.MaxLifetime {
		return s.config.MaxLifetime
	}
	return requested
}

func (s *Server) assignExternalPort(request *Message, externalAddr Address, preferFailure bool) (uint16, ResultCode) {
	wanted := request.ExternalPort
	if wanted != 0 {
		externalID := ExternalKey{Address: externalAddr, Protocol: request.Protocol, Port: wanted}
		if _, occupied := s.table.FindExternal(externalID); occupied {
			if preferFailure || request.Opcode == OpPeer {
				return 0, ResultCannotProvideExternal
			}
			assigned, ok := s.allocateFreePort(externalAddr, request.Protocol, wanted)
			if !ok {
				return 0, ResultNoResources
			}
			return assigned, ResultSuccess
		}
		return wanted, ResultSuccess
	}

	assigned, ok := s.allocateFreePort(externalAddr, request.Protocol, 0)
	if !ok {
		return 0, ResultNoResources
	}
	return assigned, ResultSuccess
}

func (s *Server) allocateFreePort(externalAddr Address, protocol uint8, preferred uint16) (uint16, bool) {
	start := int(s.config.PortStart)
	for offset := 0; offset < 65536; offset++ {
		var candidate int
		if preferred != 0 {
			candidate = int(preferred) + 1 + offset
		} else {
			candidate = start + offset
		}
		if candidate > 65535 {
			candidate %= 65536
		}
		port := uint16(candidate)
		if port == 0 {
			continue
		}
		externalID := ExternalKey{Address: externalAddr, Protocol: protocol, Port: port}
		if _, occupied := s.table.FindExternal(externalID); !occupied {
			return port, true
		}
	}
	return 0, false
}

func (s *Server) baseResponse(request *Message, code ResultCode) *Message {
	response := &Message{
		Version:    ProtocolVersion,
		Response:   true,
		Opcode:     request.Opcode,
		ResultCode: code,
		Lifetime:   s.config.ErrorLifetime,
		EpochTime:  s.Epoch(),
	}
	if request != nil {
		echoMapFields(response, request)
	}
	return response
}

func (s *Server) errorResponse(request *Message, code ResultCode) *Message {
	return s.baseResponse(request, code)
}

func (s *Server) errorResponseForPacket(packet []byte, cause error) *Message {
	code := ResultMalformedRequest
	opcode := OpMap
	var decodeError *DecodeError
	if errors.As(cause, &decodeError) && decodeError.Code != 0 {
		code = decodeError.Code
	}
	if len(packet) > 0 && packet[0] != ProtocolVersion {
		code = ResultUnsuppVersion
	}
	if len(packet) >= 2 {
		opcode = Opcode(packet[1] & opcodeMask)
	}
	return &Message{
		Version:    ProtocolVersion,
		Response:   true,
		Opcode:     opcode,
		ResultCode: code,
		Lifetime:   s.config.ErrorLifetime,
		EpochTime:  s.Epoch(),
	}
}

func (s *Server) successResponse(request *Message, mapping *Mapping) *Message {
	return &Message{
		Version:      ProtocolVersion,
		Response:     true,
		Opcode:       mapping.Opcode,
		ResultCode:   ResultSuccess,
		Lifetime:     mapping.Lifetime,
		EpochTime:    s.Epoch(),
		Nonce:        mapping.Key.Nonce,
		Protocol:     mapping.Key.Protocol,
		InternalPort: mapping.Key.InternalPort,
		ExternalPort: mapping.ExternalPort,
		ExternalIP:   mapping.ExternalAddr,
		RemotePort:   mapping.RemotePort,
		RemoteIP:     mapping.RemoteAddr,
		Options:      cloneOptions(request.Options),
	}
}

func echoMapFields(response *Message, request *Message) {
	response.Nonce = request.Nonce
	response.Protocol = request.Protocol
	response.InternalPort = request.InternalPort
	response.RemotePort = request.RemotePort
	response.RemoteIP = request.RemoteIP
}
