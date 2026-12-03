package dane_test

import (
	"bytes"
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"testing"
	"time"

	dane "formal.local/w04-f7a0b3d236"
)

type gsbDNSAnswer struct {
	name   string
	rtype  uint16
	rclass uint16
	ttl    uint32
	rdata  []byte
}

func gsbEncodeDNSName(name string) ([]byte, error) {
	var encoded []byte
	trimmed := strings.TrimSuffix(strings.TrimSpace(name), ".")
	if trimmed == "" {
		return []byte{0}, nil
	}
	for _, label := range strings.Split(trimmed, ".") {
		if label == "" || len(label) > 63 {
			return nil, fmt.Errorf("invalid DNS label %q", label)
		}
		encoded = append(encoded, byte(len(label)))
		encoded = append(encoded, label...)
	}
	encoded = append(encoded, 0)
	return encoded, nil
}

// gsbBuildDNSResponse assembles a minimal DNS response with one question
// and the supplied answers. flags contains the non-QR flag bits (AD, TC,
// RCODE...); QR is always set.
func gsbBuildDNSResponse(id uint16, flags uint16, questionOwner string, answers []gsbDNSAnswer) ([]byte, error) {
	questionName, err := gsbEncodeDNSName(questionOwner)
	if err != nil {
		return nil, err
	}
	message := make([]byte, 0, 12+len(questionName)+4)
	header := make([]byte, 12)
	binary.BigEndian.PutUint16(header[0:2], id)
	binary.BigEndian.PutUint16(header[2:4], flags|0x8000)
	binary.BigEndian.PutUint16(header[4:6], 1) // QDCOUNT
	binary.BigEndian.PutUint16(header[6:8], uint16(len(answers)))
	message = append(message, header...)
	message = append(message, questionName...)
	message = append(message, 0x00, 0x34) // QTYPE = TLSA (52)
	message = append(message, 0x00, 0x01) // QCLASS = IN

	for _, answer := range answers {
		name, err := gsbEncodeDNSName(answer.name)
		if err != nil {
			return nil, err
		}
		message = append(message, name...)
		fixed := make([]byte, 10)
		binary.BigEndian.PutUint16(fixed[0:2], answer.rtype)
		class := answer.rclass
		if class == 0 {
			class = 1
		}
		binary.BigEndian.PutUint16(fixed[2:4], class)
		binary.BigEndian.PutUint32(fixed[4:8], answer.ttl)
		binary.BigEndian.PutUint16(fixed[8:10], uint16(len(answer.rdata)))
		message = append(message, fixed...)
		message = append(message, answer.rdata...)
	}
	return message, nil
}

func gsbTLSARdata(usage, selector, matching byte, association []byte) []byte {
	return append([]byte{usage, selector, matching}, association...)
}

// gsbServeUDPPipe answers one DNS query on an in-memory pipe without any
// real socket. The pipe models the unframed UDP transport.
func gsbServeUDPPipe(server net.Conn, owner string, flags uint16, answers []gsbDNSAnswer) {
	go func() {
		defer server.Close()
		buffer := make([]byte, 4096)
		n, err := server.Read(buffer)
		if err != nil || n < 12 {
			return
		}
		queryID := binary.BigEndian.Uint16(buffer[0:2])
		response, err := gsbBuildDNSResponse(queryID, flags, owner, answers)
		if err != nil {
			return
		}
		_, _ = server.Write(response)
	}()
}

// gsbServeTCPPipe answers one length-prefixed DNS query on an in-memory pipe,
// modelling the TCP transport's 2-byte length framing.
func gsbServeTCPPipe(server net.Conn, owner string, flags uint16, answers []gsbDNSAnswer) {
	go func() {
		defer server.Close()
		var lengthPrefix [2]byte
		if _, err := io.ReadFull(server, lengthPrefix[:]); err != nil {
			return
		}
		queryLength := int(binary.BigEndian.Uint16(lengthPrefix[:]))
		query := make([]byte, queryLength)
		if _, err := io.ReadFull(server, query); err != nil {
			return
		}
		queryID := binary.BigEndian.Uint16(query[0:2])
		response, err := gsbBuildDNSResponse(queryID, flags, owner, answers)
		if err != nil {
			return
		}
		framed := make([]byte, 2+len(response))
		binary.BigEndian.PutUint16(framed[0:2], uint16(len(response)))
		copy(framed[2:], response)
		_, _ = server.Write(framed)
	}()
}

func TestBuildTLSAQueryWireFormat(t *testing.T) {
	query, err := dane.BuildTLSAQuery("_443._tcp.mail.example.com", 0x1234)
	if err != nil {
		t.Fatalf("BuildTLSAQuery: %v", err)
	}
	if len(query) < 12 {
		t.Fatalf("query too short: %d bytes", len(query))
	}
	if got := binary.BigEndian.Uint16(query[0:2]); got != 0x1234 {
		t.Fatalf("ID = %#04x, want 0x1234", got)
	}
	if got := binary.BigEndian.Uint16(query[2:4]); got != 0x0100 {
		t.Fatalf("flags = %#04x, want RD=1 (0x0100)", got)
	}
	if got := binary.BigEndian.Uint16(query[4:6]); got != 1 {
		t.Fatalf("QDCOUNT = %d, want 1", got)
	}
	if !bytes.Contains(query, []byte{4, '_', '4', '4', '3'}) {
		t.Fatal("query does not encode the _443 label")
	}
	if want := []byte{0x00, 0x34, 0x00, 0x01}; !bytes.Equal(query[len(query)-4:], want) {
		t.Fatalf("query tail = % x, want QTYPE=TLSA QCLASS=IN (% x)", query[len(query)-4:], want)
	}
}

func TestParseTLSAResponse(t *testing.T) {
	owner := "_443._tcp.mail.example.com"
	sha256Association := bytes.Repeat([]byte{0xAB}, 32)
	exactCertAssociation := []byte{0x30, 0x82, 0x01, 0x00, 0x02, 0x01, 0x01}
	cnameTarget, err := gsbEncodeDNSName("cdn.example.net")
	if err != nil {
		t.Fatal(err)
	}
	answers := []gsbDNSAnswer{
		{
			name:  owner,
			rtype: 52,
			ttl:   60,
			rdata: gsbTLSARdata(3, 1, 1, sha256Association),
		},
		{
			name:  owner,
			rtype: 52,
			ttl:   60,
			rdata: gsbTLSARdata(0, 0, 0, exactCertAssociation),
		},
		{
			name:  "mail.example.com",
			rtype: 5, // CNAME must be skipped
			ttl:   30,
			rdata: cnameTarget,
		},
	}

	message, err := gsbBuildDNSResponse(0x4242, 0x0020 /* AD */, owner, answers)
	if err != nil {
		t.Fatal(err)
	}
	recordSet, err := dane.ParseTLSAResponse(message)
	if err != nil {
		t.Fatalf("ParseTLSAResponse: %v", err)
	}
	if !recordSet.DNSSECSecure {
		t.Fatal("AD bit must set DNSSECSecure")
	}
	if recordSet.RCode != 0 {
		t.Fatalf("RCode = %d, want 0", recordSet.RCode)
	}
	if len(recordSet.Records) != 2 {
		t.Fatalf("got %d TLSA records, want 2 (CNAME skipped)", len(recordSet.Records))
	}
	first := recordSet.Records[0]
	if first.Usage != dane.UsageDANEEE || first.Selector != dane.SelectorSPKI || first.MatchingType != dane.MatchingSHA256 {
		t.Fatalf("first record fields wrong: %+v", first)
	}
	if !bytes.Equal(first.Association, sha256Association) {
		t.Fatal("first association payload mismatch")
	}
	second := recordSet.Records[1]
	if second.Usage != dane.UsagePKIXTA || second.Selector != dane.SelectorCertificate || second.MatchingType != dane.MatchingExact {
		t.Fatalf("second record fields wrong: %+v", second)
	}
	if !bytes.Equal(second.Association, exactCertAssociation) {
		t.Fatal("second association payload mismatch")
	}

	// Without the AD bit the RRset must be reported unsecure.
	unsecureMessage, err := gsbBuildDNSResponse(0x4242, 0x0000, owner, answers[:1])
	if err != nil {
		t.Fatal(err)
	}
	unsecureSet, err := dane.ParseTLSAResponse(unsecureMessage)
	if err != nil {
		t.Fatal(err)
	}
	if unsecureSet.DNSSECSecure {
		t.Fatal("response without AD must not be marked DNSSEC secure")
	}

	// TC bit is surfaced for UDP->TCP fallback.
	truncatedMessage, err := gsbBuildDNSResponse(0x4242, 0x0200 /* TC */, owner, nil)
	if err != nil {
		t.Fatal(err)
	}
	truncatedSet, err := dane.ParseTLSAResponse(truncatedMessage)
	if err != nil {
		t.Fatal(err)
	}
	if !truncatedSet.Truncated {
		t.Fatal("TC bit must set Truncated")
	}

	// Malformed messages must error.
	if _, err := dane.ParseTLSAResponse([]byte{1, 2, 3}); err == nil {
		t.Fatal("short message should error")
	}
	notResponse, err := gsbBuildDNSResponse(1, 0x0000, owner, nil)
	if err != nil {
		t.Fatal(err)
	}
	notResponse[2] = 0x00 // clear QR in flags high byte
	notResponse[3] = 0x00
	if _, err := dane.ParseTLSAResponse(notResponse); err == nil {
		t.Fatal("message without QR should error")
	}

	overrun := append([]byte(nil), message...)
	overrun = overrun[:len(overrun)-1] // truncate final byte -> RDATA overrun
	if _, err := dane.ParseTLSAResponse(overrun); err == nil {
		t.Fatal("truncated RDATA should error")
	}
}

// TestDNSResolverUDPExchangeOverPipe exercises the full UDP exchange and
// decoding path over an in-memory pipe (no socket permissions required).
func TestDNSResolverUDPExchangeOverPipe(t *testing.T) {
	owner := "_443._tcp.mail.loopback.example"
	resolver := dane.NewDNSResolver("resolver.test:53")
	resolver.Timeout = 3 * time.Second
	resolver.DialContext = func(_ context.Context, network, _ string) (net.Conn, error) {
		if network != "udp" {
			t.Errorf("first dial network = %q, want udp", network)
		}
		client, server := net.Pipe()
		gsbServeUDPPipe(server, owner, 0x0020, []gsbDNSAnswer{{
			name:  owner,
			rtype: 52,
			ttl:   30,
			rdata: gsbTLSARdata(3, 0, 1, bytes.Repeat([]byte{0x01}, 32)),
		}})
		return client, nil
	}

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	recordSet, err := resolver.FetchTLSA(ctx, owner)
	if err != nil {
		t.Fatalf("FetchTLSA over UDP pipe: %v", err)
	}
	if recordSet.Owner != owner {
		t.Fatalf("Owner = %q, want %q", recordSet.Owner, owner)
	}
	if !recordSet.DNSSECSecure {
		t.Fatal("AD response should be DNSSEC secure")
	}
	if len(recordSet.Records) != 1 {
		t.Fatalf("records = %d, want 1", len(recordSet.Records))
	}
	record := recordSet.Records[0]
	if record.Usage != dane.UsageDANEEE || record.MatchingType != dane.MatchingSHA256 || len(record.Association) != 32 {
		t.Fatalf("unexpected record: %+v", record)
	}
}

// TestDNSResolverTCPFallbackOverPipe verifies the TC-triggered UDP -> TCP
// retry and the TCP length framing using in-memory pipes.
func TestDNSResolverTCPFallbackOverPipe(t *testing.T) {
	owner := "_443._tcp.mail.fallback.example"
	resolver := dane.NewDNSResolver("resolver.test:53")
	resolver.Timeout = 3 * time.Second
	udpDials, tcpDials := 0, 0
	resolver.DialContext = func(_ context.Context, network, _ string) (net.Conn, error) {
		switch network {
		case "udp":
			udpDials++
			client, server := net.Pipe()
			gsbServeUDPPipe(server, owner, 0x0200 /* TC */, nil)
			return client, nil
		case "tcp":
			tcpDials++
			client, server := net.Pipe()
			gsbServeTCPPipe(server, owner, 0x0020, []gsbDNSAnswer{{
				name:  owner,
				rtype: 52,
				ttl:   60,
				rdata: gsbTLSARdata(2, 1, 2, bytes.Repeat([]byte{0x02}, 64)),
			}})
			return client, nil
		default:
			return nil, fmt.Errorf("unexpected dial network %q", network)
		}
	}

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	recordSet, err := resolver.FetchTLSA(ctx, owner)
	if err != nil {
		t.Fatalf("FetchTLSA with TCP fallback failed: %v", err)
	}
	if udpDials != 1 || tcpDials != 1 {
		t.Fatalf("dials: udp=%d tcp=%d, want 1 each", udpDials, tcpDials)
	}
	if !recordSet.DNSSECSecure || len(recordSet.Records) != 1 {
		t.Fatalf("unexpected fallback record set: %+v", recordSet)
	}
	record := recordSet.Records[0]
	if record.Usage != dane.UsageDANETA || record.Selector != dane.SelectorSPKI ||
		record.MatchingType != dane.MatchingSHA512 || len(record.Association) != 64 {
		t.Fatalf("TCP fallback returned wrong record: %+v", record)
	}
}

// TestDNSResolverRCodeErrorOverPipe ensures non-NOERROR/NXDOMAIN RCODEs
// surface as errors through the transport seam.
func TestDNSResolverRCodeErrorOverPipe(t *testing.T) {
	owner := "_443._tcp.mail.rcode.example"
	resolver := dane.NewDNSResolver("resolver.test:53")
	resolver.Timeout = 3 * time.Second
	resolver.DialContext = func(_ context.Context, network, _ string) (net.Conn, error) {
		if network != "udp" {
			t.Fatalf("expected UDP dial, got %q", network)
		}
		client, server := net.Pipe()
		gsbServeUDPPipe(server, owner, 0x0002 /* RCODE=SERVFAIL */, nil)
		return client, nil
	}

	_, err := resolver.FetchTLSA(context.Background(), owner)
	if err == nil || !strings.Contains(err.Error(), "RCODE 2") {
		t.Fatalf("expected RCODE 2 error, got %v", err)
	}
}

// TestDNSResolverDialError propagates transport dial failures.
func TestDNSResolverDialError(t *testing.T) {
	resolver := dane.NewDNSResolver("resolver.test:53")
	resolver.DialContext = func(context.Context, string, string) (net.Conn, error) {
		return nil, errors.New("dial denied")
	}
	if _, err := resolver.FetchTLSA(context.Background(), "_443._tcp.example.com"); err == nil {
		t.Fatal("expected dial error to propagate")
	}
}
