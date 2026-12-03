package happyeyeballs

import (
	"context"
	"errors"
	"fmt"
	"net"
	"strconv"
	"syscall"
)

// Family identifies an IP address family.
type Family int

const (
	// FamilyUnknown is used when an address has no recognizable IP family.
	FamilyUnknown Family = iota
	// FamilyIPv4 is the IPv4 (A record) family.
	FamilyIPv4
	// FamilyIPv6 is the IPv6 (AAAA record) family.
	FamilyIPv6
)

// String returns the canonical family name.
func (f Family) String() string {
	switch f {
	case FamilyIPv4:
		return "ipv4"
	case FamilyIPv6:
		return "ipv6"
	default:
		return "unknown"
	}
}

// Address is one resolved candidate endpoint.
type Address struct {
	// IP is the candidate address. IPv4 addresses may be represented in
	// either 4-byte or 16-byte form.
	IP net.IP
	// Port is the destination TCP/UDP port.
	Port int
	// Zone is the optional IPv6 scope zone (without the leading '%').
	Zone string
}

// Family reports the address family of the candidate.
func (a Address) Family() Family {
	if a.IP == nil {
		return FamilyUnknown
	}
	if a.IP.To4() != nil {
		return FamilyIPv4
	}
	return FamilyIPv6
}

// NetworkAddress renders the endpoint as a dial address ("host:port"),
// bracketing IPv6 literals as required by net.JoinHostPort.
func (a Address) NetworkAddress() string {
	host := a.IP.String()
	if a.Zone != "" {
		host += "%" + a.Zone
	}
	return net.JoinHostPort(host, strconv.Itoa(a.Port))
}

// DNSResolver is the injectable DNS resolution abstraction. The engine
// invokes LookupA and LookupAAAA concurrently, so implementations must be
// safe for concurrent use and should honor context cancellation.
type DNSResolver interface {
	// LookupA returns IPv4 addresses for host (the DNS A query).
	LookupA(ctx context.Context, host string) ([]net.IP, error)
	// LookupAAAA returns IPv6 addresses for host (the DNS AAAA query).
	LookupAAAA(ctx context.Context, host string) ([]net.IP, error)
}

// Dialer is the injectable single-endpoint dial abstraction. The engine
// never calls the net package directly for connection attempts.
type Dialer interface {
	// DialContext establishes one connection to address (a "host:port"
	// string) using network (for example "tcp").
	DialContext(ctx context.Context, network, address string) (net.Conn, error)
}

// FastFailureClassifier reports whether a dial error is an immediate,
// deterministic failure that should advance the schedule without waiting
// for the Connection Attempt Delay.
type FastFailureClassifier func(error) bool

// IsConnectionRefused reports whether err is or wraps syscall.ECONNREFUSED.
// It understands the *net.OpError wrapping produced by net.Dialer.
func IsConnectionRefused(err error) bool {
	return errors.Is(err, syscall.ECONNREFUSED)
}

// NoAddressesError is returned when resolution completes but yields no
// usable address from either family.
type NoAddressesError struct {
	// Host is the queried hostname.
	Host string
	// AError is the A-query error, if any.
	AError error
	// AAAAError is the AAAA-query error, if any.
	AAAAError error
}

// Error implements the error interface.
func (e *NoAddressesError) Error() string {
	if e == nil {
		return "happyeyeballs: no addresses"
	}
	return fmt.Sprintf("happyeyeballs: no usable addresses for %q (A: %v, AAAA: %v)", e.Host, e.AError, e.AAAAError)
}

// Unwrap exposes both underlying resolution errors to errors.Is/As.
func (e *NoAddressesError) Unwrap() []error {
	if e == nil {
		return nil
	}
	var errs []error
	if e.AError != nil {
		errs = append(errs, e.AError)
	}
	if e.AAAAError != nil {
		errs = append(errs, e.AAAAError)
	}
	return errs
}

// AttemptError records a single failed candidate attempt.
type AttemptError struct {
	// Index is the candidate position in the scheduled order.
	Index int
	// Address is the candidate that failed.
	Address Address
	// Err is the dial error.
	Err error
}

// Error implements the error interface.
func (e AttemptError) Error() string {
	return fmt.Sprintf("dial %s: %v", e.Address.NetworkAddress(), e.Err)
}

// Unwrap returns the underlying dial error.
func (e AttemptError) Unwrap() error { return e.Err }

// DialError is returned when every scheduled candidate attempt failed.
type DialError struct {
	// Network is the dial network ("tcp" by default).
	Network string
	// Host is the resolved hostname (or literal host).
	Host string
	// Attempts holds one AttemptError per candidate, in schedule order.
	Attempts []AttemptError
}

// Error implements the error interface, summarizing the first failure.
func (e *DialError) Error() string {
	if e == nil || len(e.Attempts) == 0 {
		return "happyeyeballs: all connection attempts failed"
	}
	first := e.Attempts[0]
	return fmt.Sprintf("happyeyeballs: all %d connection attempts for %s/%s failed: %v", len(e.Attempts), e.Network, e.Host, first.Err)
}

// Unwrap exposes every per-candidate error so errors.Is can match sentinel
// errors such as syscall.ECONNREFUSED across the whole attempt set.
func (e *DialError) Unwrap() []error {
	if e == nil {
		return nil
	}
	errs := make([]error, len(e.Attempts))
	for i := range e.Attempts {
		errs[i] = e.Attempts[i]
	}
	return errs
}

// FirstError returns the error of the first scheduled attempt, or nil.
func (e *DialError) FirstError() error {
	if e == nil || len(e.Attempts) == 0 {
		return nil
	}
	return e.Attempts[0].Err
}
