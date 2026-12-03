package dane_test

import (
	"bytes"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/binary"
	"errors"
	"testing"

	dane "formal.local/w04-f7a0b3d236"
)

func TestUsageAndRecordString(t *testing.T) {
	cases := map[any]string{
		dane.UsagePKIXTA:         "PKIX-TA(0)",
		dane.UsagePKIXEE:         "PKIX-EE(1)",
		dane.UsageDANETA:         "DANE-TA(2)",
		dane.UsageDANEEE:         "DANE-EE(3)",
		dane.Usage(9):            "Usage(9)",
		dane.SelectorCertificate: "Cert(0)",
		dane.SelectorSPKI:        "SPKI(1)",
		dane.Selector(8):         "Selector(8)",
		dane.MatchingExact:       "Exact(0)",
		dane.MatchingSHA256:      "SHA2-256(1)",
		dane.MatchingSHA512:      "SHA2-512(2)",
		dane.MatchingType(4):     "MatchingType(4)",
	}
	for value, want := range cases {
		var got string
		switch v := value.(type) {
		case dane.Usage:
			got = v.String()
		case dane.Selector:
			got = v.String()
		case dane.MatchingType:
			got = v.String()
		}
		if got != want {
			t.Errorf("String() = %q, want %q", got, want)
		}
	}
	record := dane.TLSA{Usage: dane.UsageDANEEE, Selector: dane.SelectorSPKI, MatchingType: dane.MatchingSHA256, Association: make([]byte, 32)}
	if got := record.String(); got == "" || !bytes.Contains([]byte(got), []byte("DANE-EE(3)")) {
		t.Fatalf("TLSA.String() = %q", got)
	}
}

func TestAssociationForErrorBranches(t *testing.T) {
	if _, err := dane.AssociationFor(nil, dane.SelectorCertificate, dane.MatchingExact); err == nil {
		t.Fatal("nil certificate should error")
	}
	pki := newGSBPKI(t, "assocerr")
	if _, err := dane.AssociationFor(pki.leafCert, dane.Selector(9), dane.MatchingExact); !errors.Is(err, dane.ErrInvalidTLSA) {
		t.Fatalf("bad selector should wrap ErrInvalidTLSA, got %v", err)
	}
	if _, err := dane.AssociationFor(pki.leafCert, dane.SelectorCertificate, dane.MatchingType(9)); !errors.Is(err, dane.ErrInvalidTLSA) {
		t.Fatalf("bad matching type should wrap ErrInvalidTLSA, got %v", err)
	}
}

// TestPKIXTAMatchButPKIXPathFails covers the usage-0 branch where the TLSA
// association matches a chain CA but mandatory PKIX validation cannot build
// a trusted path. The outcome is a PKIX error that still blocks downgrade.
func TestPKIXTAMatchButPKIXPathFails(t *testing.T) {
	pki := newGSBPKI(t, "pkixtafail")
	record := gsbTLSARecord(t, pki.rootCert, dane.UsagePKIXTA, dane.SelectorCertificate, dane.MatchingExact)
	recordSet := gsbSecureSet(pki.owner(), record)

	emptyRoots := x509.NewCertPool()
	_, err := dane.Verify(recordSet, pki.chain(), dane.Options{Roots: emptyRoots})
	if !errors.Is(err, dane.ErrPKIXValidation) {
		t.Fatalf("Verify expected ErrPKIXValidation, got %v", err)
	}

	decision, err := dane.Authenticate(recordSet, pki.chain(), dane.Options{Roots: emptyRoots})
	if decision != nil {
		t.Fatalf("failed policy must return nil decision, got %+v", decision)
	}
	if !errors.Is(err, dane.ErrDowngradeBlocked) || !errors.Is(err, dane.ErrPKIXValidation) {
		t.Fatalf("expected downgrade-blocked PKIX error, got %v", err)
	}
}

func TestFetchAndAuthenticateNilFetcher(t *testing.T) {
	pki := newGSBPKI(t, "nilfetch")
	if _, err := dane.FetchAndAuthenticate(context.Background(), nil, pki.owner(), pki.chain(), dane.Options{}); err == nil {
		t.Fatal("nil fetcher must return an error")
	}
}

func TestTLSVerifyConnectionCallbackFetcherError(t *testing.T) {
	pki := newGSBPKI(t, "cberr")
	callback := dane.NewTLSVerifyConnection(&gsbFakeFetcher{err: errors.New("resolver unreachable")}, pki.owner(), dane.Options{})
	state := tls.ConnectionState{ServerName: pki.serverName(), PeerCertificates: pki.chain()}
	if err := callback(state); err == nil {
		t.Fatal("callback must propagate fetcher errors")
	}
}

// TestParseTLSAResponseCompressedName verifies decoding of a compression
// pointer in an answer name pointing back at the question section, as real
// DNS responses commonly encode names.
func TestParseTLSAResponseCompressedName(t *testing.T) {
	owner := "_443._tcp.compressed.example"
	questionName, err := gsbEncodeDNSName(owner)
	if err != nil {
		t.Fatal(err)
	}

	message := make([]byte, 0, 12+len(questionName)+4+2+10+35)
	header := make([]byte, 12)
	binary.BigEndian.PutUint16(header[0:2], 0x7777)
	binary.BigEndian.PutUint16(header[2:4], 0x8020) // QR + AD
	binary.BigEndian.PutUint16(header[4:6], 1)      // QDCOUNT
	binary.BigEndian.PutUint16(header[6:8], 1)      // ANCOUNT
	message = append(message, header...)
	questionStart := len(message)
	message = append(message, questionName...)
	message = append(message, 0x00, 0x34, 0x00, 0x01) // QTYPE TLSA, QCLASS IN

	// Answer name is a compression pointer to the question name at offset 12.
	message = append(message, 0xc0, byte(questionStart))
	fixed := make([]byte, 10)
	binary.BigEndian.PutUint16(fixed[0:2], 52)
	binary.BigEndian.PutUint16(fixed[2:4], 1)
	binary.BigEndian.PutUint32(fixed[4:8], 60)
	association := bytes.Repeat([]byte{0x09}, 32)
	rdata := gsbTLSARdata(3, 0, 1, association)
	binary.BigEndian.PutUint16(fixed[8:10], uint16(len(rdata)))
	message = append(message, fixed...)
	message = append(message, rdata...)

	recordSet, err := dane.ParseTLSAResponse(message)
	if err != nil {
		t.Fatalf("ParseTLSAResponse with compressed name: %v", err)
	}
	if !recordSet.DNSSECSecure || len(recordSet.Records) != 1 {
		t.Fatalf("unexpected set: %+v", recordSet)
	}
	record := recordSet.Records[0]
	if record.Usage != dane.UsageDANEEE || record.MatchingType != dane.MatchingSHA256 ||
		!bytes.Equal(record.Association, association) {
		t.Fatalf("compressed-name TLSA decoded wrong: %+v", record)
	}
}
