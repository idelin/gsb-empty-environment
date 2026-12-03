package happyeyeballs

import (
	"context"
	"net"
)

// NetResolver adapts the standard library *net.Resolver to DNSResolver.
// The zero value uses net.DefaultResolver.
type NetResolver struct {
	// Resolver is the underlying resolver. nil selects net.DefaultResolver.
	Resolver *net.Resolver
}

func (r NetResolver) resolver() *net.Resolver {
	if r.Resolver != nil {
		return r.Resolver
	}
	return net.DefaultResolver
}

// LookupA performs an IPv4 (A) lookup via net.Resolver.LookupIP("ip4").
func (r NetResolver) LookupA(ctx context.Context, host string) ([]net.IP, error) {
	return r.resolver().LookupIP(ctx, "ip4", host)
}

// LookupAAAA performs an IPv6 (AAAA) lookup via net.Resolver.LookupIP("ip6").
func (r NetResolver) LookupAAAA(ctx context.Context, host string) ([]net.IP, error) {
	return r.resolver().LookupIP(ctx, "ip6", host)
}

// NetDialer adapts the standard library *net.Dialer to Dialer. The zero
// value uses a default *net.Dialer.
type NetDialer struct {
	// Dialer is the underlying dialer. nil selects &net.Dialer{}.
	Dialer *net.Dialer
}

func (d NetDialer) dialer() *net.Dialer {
	if d.Dialer != nil {
		return d.Dialer
	}
	return &net.Dialer{}
}

// DialContext dials address with the underlying net.Dialer.
func (d NetDialer) DialContext(ctx context.Context, network, address string) (net.Conn, error) {
	return d.dialer().DialContext(ctx, network, address)
}
