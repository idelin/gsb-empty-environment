package dane

import (
	"context"
	"crypto/rand"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"time"
)

const (
	dnsTypeTLSA      uint16 = 52 // RFC 6698
	dnsClassIN       uint16 = 1
	dnsHeaderLength         = 12
	dnsMaxUDPPayload        = 65535
	dnsFlagQR        uint16 = 0x8000
	dnsFlagTC        uint16 = 0x0200
	dnsFlagAD        uint16 = 0x0020
	dnsRCodeMask     uint16 = 0x000f
)

// TLSAFetcher retrieves the TLSA RRset for an owner name. Implementations
// are responsible for obtaining DNSSEC validation state: a validating
// resolver can expose the AD bit (see DNSResolver), or a local validator
// can verify the RRSIG/DS chain and set RecordSet.DNSSECSecure.
type TLSAFetcher interface {
	FetchTLSA(ctx context.Context, owner string) (*RecordSet, error)
}

// DNSResolver is a minimal, standard-library-only DNS client for TLSA
// lookups. It speaks DNS over UDP with TCP fallback on truncation and decodes
// TLSA (type 52) RDATA.
//
// DNSSEC validation is performed by the upstream resolver: RecordSet.
// DNSSECSecure is set from the response Authenticated Data (AD) bit. Point
// Server at a DNSSEC-validating resolver (for example a local Unbound or
// system resolver configured with DNSSEC) or at a resolver reachable over a
// trusted channel. Querying a non-validating resolver yields AD=0 and the
// verifier will reject the records.
type DNSResolver struct {
	// Server is the resolver address in host:port form (e.g.
	// "127.0.0.1:53"). A bare host defaults to port 53.
	Server string
	// Timeout is the per-request network timeout. Zero defaults to 5s.
	Timeout time.Duration
	// DialContext, when non-nil, overrides the default net.Dialer used for
	// the UDP and TCP transports. It is intended for tests and for custom
	// transports (for example an in-memory or trusted-channel dialer).
	DialContext func(ctx context.Context, network, address string) (net.Conn, error)
}

// NewDNSResolver creates a DNSResolver targeting server.
func NewDNSResolver(server string) *DNSResolver {
	return &DNSResolver{Server: server, Timeout: 5 * time.Second}
}

// LookupTLSA is a convenience wrapper around NewDNSResolver.
func LookupTLSA(ctx context.Context, server, owner string) (*RecordSet, error) {
	return NewDNSResolver(server).FetchTLSA(ctx, owner)
}

// FetchTLSA issues a TLSA query for owner and returns the decoded RRset with
// its DNSSEC AD state. NXDOMAIN (RCODE 3) yields an empty RecordSet rather
// than an error; other non-zero RCODEs are returned as errors.
func (r *DNSResolver) FetchTLSA(ctx context.Context, owner string) (*RecordSet, error) {
	server := r.Server
	if strings.TrimSpace(server) == "" {
		server = "127.0.0.1:53"
	}
	if _, _, err := net.SplitHostPort(server); err != nil {
		server = net.JoinHostPort(server, "53")
	}
	timeout := r.Timeout
	if timeout <= 0 {
		timeout = 5 * time.Second
	}

	queryID, err := newDNSQueryID()
	if err != nil {
		return nil, err
	}
	query, err := BuildTLSAQuery(owner, queryID)
	if err != nil {
		return nil, err
	}

	message, err := r.exchangeUDP(ctx, server, query, timeout)
	if err != nil {
		return nil, err
	}
	recordSet, err := ParseTLSAResponse(message)
	if err != nil {
		return nil, err
	}
	recordSet.Owner = owner

	if recordSet.RCode != 0 && recordSet.RCode != 3 {
		return nil, fmt.Errorf("dane: DNS resolver %s returned RCODE %d for %s", server, recordSet.RCode, owner)
	}
	if recordSet.Truncated {
		tcpMessage, tcpErr := r.exchangeTCP(ctx, server, query, timeout)
		if tcpErr != nil {
			return nil, fmt.Errorf("dane: TCP retry after truncation for %s: %w", owner, tcpErr)
		}
		tcpSet, parseErr := ParseTLSAResponse(tcpMessage)
		if parseErr != nil {
			return nil, parseErr
		}
		tcpSet.Owner = owner
		if tcpSet.RCode != 0 && tcpSet.RCode != 3 {
			return nil, fmt.Errorf("dane: DNS resolver %s returned RCODE %d for %s over TCP", server, tcpSet.RCode, owner)
		}
		return tcpSet, nil
	}
	return recordSet, nil
}

func (r *DNSResolver) exchangeUDP(ctx context.Context, server string, query []byte, timeout time.Duration) ([]byte, error) {
	conn, err := r.dial(ctx, "udp", server, timeout)
	if err != nil {
		return nil, fmt.Errorf("dane: dial UDP resolver %s: %w", server, err)
	}
	defer conn.Close()
	deadline := time.Now().Add(timeout)
	if ctxDeadline, ok := ctx.Deadline(); ok && ctxDeadline.Before(deadline) {
		deadline = ctxDeadline
	}
	if err := conn.SetDeadline(deadline); err != nil {
		return nil, fmt.Errorf("dane: set UDP deadline: %w", err)
	}
	if _, err := conn.Write(query); err != nil {
		return nil, fmt.Errorf("dane: write DNS query: %w", err)
	}
	buffer := make([]byte, dnsMaxUDPPayload)
	n, err := conn.Read(buffer)
	if err != nil {
		return nil, fmt.Errorf("dane: read DNS response: %w", err)
	}
	return buffer[:n], nil
}

func (r *DNSResolver) exchangeTCP(ctx context.Context, server string, query []byte, timeout time.Duration) ([]byte, error) {
	conn, err := r.dial(ctx, "tcp", server, timeout)
	if err != nil {
		return nil, fmt.Errorf("dane: dial TCP resolver %s: %w", server, err)
	}
	defer conn.Close()
	deadline := time.Now().Add(timeout)
	if ctxDeadline, ok := ctx.Deadline(); ok && ctxDeadline.Before(deadline) {
		deadline = ctxDeadline
	}
	if err := conn.SetDeadline(deadline); err != nil {
		return nil, fmt.Errorf("dane: set TCP deadline: %w", err)
	}
	lengthPrefix := make([]byte, 2)
	binary.BigEndian.PutUint16(lengthPrefix, uint16(len(query)))
	if _, err := conn.Write(lengthPrefix); err != nil {
		return nil, fmt.Errorf("dane: write TCP DNS length: %w", err)
	}
	if _, err := conn.Write(query); err != nil {
		return nil, fmt.Errorf("dane: write TCP DNS query: %w", err)
	}
	var responseLength [2]byte
	if _, err := io.ReadFull(conn, responseLength[:]); err != nil {
		return nil, fmt.Errorf("dane: read TCP DNS length: %w", err)
	}
	messageLength := int(binary.BigEndian.Uint16(responseLength[:]))
	if messageLength < dnsHeaderLength || messageLength > dnsMaxUDPPayload {
		return nil, fmt.Errorf("dane: TCP DNS response has invalid length %d", messageLength)
	}
	message := make([]byte, messageLength)
	if _, err := io.ReadFull(conn, message); err != nil {
		return nil, fmt.Errorf("dane: read TCP DNS response: %w", err)
	}
	return message, nil
}

func (r *DNSResolver) dial(ctx context.Context, network, server string, timeout time.Duration) (net.Conn, error) {
	if r.DialContext != nil {
		return r.DialContext(ctx, network, server)
	}
	dialer := net.Dialer{Timeout: timeout}
	return dialer.DialContext(ctx, network, server)
}

func newDNSQueryID() (uint16, error) {
	var identifier [2]byte
	if _, err := rand.Read(identifier[:]); err != nil {
		return 0, fmt.Errorf("dane: generate DNS query id: %w", err)
	}
	return binary.BigEndian.Uint16(identifier[:]), nil
}

// BuildTLSAQuery encodes a DNS query for the TLSA (type 52) record of owner
// in class IN with the recursion-desired flag set.
func BuildTLSAQuery(owner string, id uint16) ([]byte, error) {
	name, err := encodeDomainName(owner)
	if err != nil {
		return nil, err
	}
	message := make([]byte, 0, dnsHeaderLength+len(name)+4)
	header := make([]byte, dnsHeaderLength)
	binary.BigEndian.PutUint16(header[0:2], id)
	binary.BigEndian.PutUint16(header[2:4], 0x0100) // RD=1, all other flags zero
	binary.BigEndian.PutUint16(header[4:6], 1)      // QDCOUNT
	// ANCOUNT, NSCOUNT, ARCOUNT remain zero.
	message = append(message, header...)
	message = append(message, name...)
	message = append(message, byte(dnsTypeTLSA>>8), byte(dnsTypeTLSA))
	message = append(message, byte(dnsClassIN>>8), byte(dnsClassIN))
	return message, nil
}

func encodeDomainName(owner string) ([]byte, error) {
	trimmed := strings.TrimSpace(owner)
	if trimmed == "" {
		return nil, errors.New("dane: empty DNS owner name")
	}
	trimmed = strings.TrimSuffix(trimmed, ".")
	if trimmed == "" {
		return []byte{0}, nil // root
	}
	var encoded []byte
	for _, label := range strings.Split(trimmed, ".") {
		if label == "" {
			return nil, fmt.Errorf("dane: empty label in owner name %q", owner)
		}
		if len(label) > 63 {
			return nil, fmt.Errorf("dane: DNS label %q exceeds 63 octets", label)
		}
		encoded = append(encoded, byte(len(label)))
		encoded = append(encoded, label...)
	}
	encoded = append(encoded, 0)
	if len(encoded) > 255 {
		return nil, fmt.Errorf("dane: DNS name %q exceeds 255 octets", owner)
	}
	return encoded, nil
}

// ParseTLSAResponse decodes a DNS response message and extracts its TLSA
// records. The AD bit is reflected in RecordSet.DNSSECSecure and the TC bit
// in RecordSet.Truncated. Malformed messages return an error.
func ParseTLSAResponse(message []byte) (*RecordSet, error) {
	if len(message) < dnsHeaderLength {
		return nil, fmt.Errorf("dane: DNS response too short: %d bytes", len(message))
	}
	flags := binary.BigEndian.Uint16(message[2:4])
	if flags&dnsFlagQR == 0 {
		return nil, errors.New("dane: DNS message is not a response")
	}
	recordSet := &RecordSet{
		DNSSECSecure: flags&dnsFlagAD != 0,
		Truncated:    flags&dnsFlagTC != 0,
		RCode:        uint16(flags & dnsRCodeMask),
	}
	questionCount := int(binary.BigEndian.Uint16(message[4:6]))
	answerCount := int(binary.BigEndian.Uint16(message[6:8]))

	offset := dnsHeaderLength
	for question := 0; question < questionCount; question++ {
		_, next, err := decodeDomainName(message, offset)
		if err != nil {
			return nil, fmt.Errorf("dane: decoding question name: %w", err)
		}
		offset = next
		if offset+4 > len(message) {
			return nil, errors.New("dane: truncated question tail")
		}
		offset += 4 // QTYPE + QCLASS
	}

	for answer := 0; answer < answerCount; answer++ {
		_, next, err := decodeDomainName(message, offset)
		if err != nil {
			return nil, fmt.Errorf("dane: decoding answer name: %w", err)
		}
		offset = next
		if offset+10 > len(message) {
			return nil, errors.New("dane: truncated answer fixed fields")
		}
		recordType := binary.BigEndian.Uint16(message[offset : offset+2])
		offset += 8 // TYPE(2) + CLASS(2) + TTL(4)
		rdLength := int(binary.BigEndian.Uint16(message[offset : offset+2]))
		offset += 2
		if offset+rdLength > len(message) {
			return nil, errors.New("dane: answer RDATA overruns message")
		}
		rdata := message[offset : offset+rdLength]
		offset += rdLength

		if recordType != dnsTypeTLSA {
			continue
		}
		if rdLength < 3 {
			return nil, fmt.Errorf("dane: TLSA RDATA too short: %d octets", rdLength)
		}
		association := make([]byte, rdLength-3)
		copy(association, rdata[3:])
		recordSet.Records = append(recordSet.Records, TLSA{
			Usage:        Usage(rdata[0]),
			Selector:     Selector(rdata[1]),
			MatchingType: MatchingType(rdata[2]),
			Association:  association,
		})
	}
	return recordSet, nil
}

// decodeDomainName decodes a (possibly compressed) DNS domain name starting at
// offset. It returns the dotted name and the offset immediately after the
// name encoding as it appears in the message.
func decodeDomainName(message []byte, start int) (string, int, error) {
	labels := make([]string, 0, 8)
	offset := start
	nextOffset := 0
	nextSet := false
	visitedPointers := make(map[int]struct{})

	for {
		if offset >= len(message) {
			return "", 0, errors.New("dane: domain name extends past message")
		}
		lengthByte := message[offset]
		if lengthByte == 0 {
			if !nextSet {
				nextOffset = offset + 1
				nextSet = true
			}
			return strings.Join(labels, "."), nextOffset, nil
		}
		if lengthByte&0xc0 == 0xc0 {
			if offset+2 > len(message) {
				return "", 0, errors.New("dane: truncated compression pointer")
			}
			pointer := int(binary.BigEndian.Uint16(message[offset:offset+2]) & 0x3fff)
			if !nextSet {
				nextOffset = offset + 2
				nextSet = true
			}
			if _, seen := visitedPointers[pointer]; seen {
				return "", 0, errors.New("dane: compression pointer loop")
			}
			visitedPointers[pointer] = struct{}{}
			offset = pointer
			continue
		}
		if lengthByte&0xc0 != 0 {
			return "", 0, fmt.Errorf("dane: unsupported DNS label type 0x%02x", lengthByte)
		}
		labelLength := int(lengthByte)
		offset++
		if offset+labelLength > len(message) {
			return "", 0, errors.New("dane: label extends past message")
		}
		labels = append(labels, string(message[offset:offset+labelLength]))
		offset += labelLength
	}
}
