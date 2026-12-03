package dane

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"fmt"
	"strings"
)

// TLSAOwnerName builds the TLSA owner name defined by RFC 6698 Section 3:
//
//	_<port>._<transport>.<base-domain>
//
// transport is typically "tcp" for TLS over TCP; use "udp" (DTLS), "sctp"
// or another IANA transport label when appropriate. A trailing dot on base
// is tolerated and removed.
func TLSAOwnerName(baseDomain string, port uint16, transport string) string {
	base := strings.TrimSuffix(strings.TrimSpace(baseDomain), ".")
	return fmt.Sprintf("_%d._%s.%s", port, transport, base)
}

// VerifyTLSConnection evaluates the TLSA record set against the certificates
// presented in a crypto/tls ConnectionState. When Options.ServerName is empty
// it inherits ConnectionState.ServerName (the TLS reference identity).
//
// This is the recommended entry point from a TLS handshake verification
// callback. For DANE-EE(3)/DANE-TA(2) deployments the tls.Config should set
// InsecureSkipVerify and let this package perform the full policy decision,
// because the standard library's built-in PKIX verification would otherwise
// reject private-CA chains before the DANE callback runs.
func VerifyTLSConnection(recordSet *RecordSet, connectionState tls.ConnectionState, options Options) (*Decision, error) {
	if options.ServerName == "" {
		options.ServerName = connectionState.ServerName
	}
	return Authenticate(recordSet, connectionState.PeerCertificates, options)
}

// FetchAndAuthenticate fetches the TLSA RRset for owner through fetcher and
// immediately runs the Authenticate policy against chain. It is a
// convenience for handshake code that resolves TLSA records per connection.
func FetchAndAuthenticate(ctx context.Context, fetcher TLSAFetcher, owner string, chain []*x509.Certificate, options Options) (*Decision, error) {
	if fetcher == nil {
		return nil, fmt.Errorf("dane: nil TLSA fetcher")
	}
	recordSet, err := fetcher.FetchTLSA(ctx, owner)
	if err != nil {
		return nil, fmt.Errorf("dane: TLSA lookup for %q: %w", owner, err)
	}
	return Authenticate(recordSet, chain, options)
}

// NewTLSVerifyConnection returns a tls.Config.VerifyConnection callback that
// fetches TLSA records for owner with fetcher and enforces the DANE policy.
// The callback has no context parameter, so lookups use context.Background;
// applications that need cancellation or a shared resolver should fetch the
// RecordSet themselves and call VerifyTLSConnection.
func NewTLSVerifyConnection(fetcher TLSAFetcher, owner string, options Options) func(tls.ConnectionState) error {
	return func(connectionState tls.ConnectionState) error {
		recordSet, err := fetcher.FetchTLSA(context.Background(), owner)
		if err != nil {
			return fmt.Errorf("dane: TLSA lookup for %q: %w", owner, err)
		}
		_, err = VerifyTLSConnection(recordSet, connectionState, options)
		return err
	}
}
