package happyeyeballs

import (
	"context"
	"net"
	"time"
)

// familyOutcome carries one completed family query.
type familyOutcome struct {
	family Family
	ips    []net.IP
	err    error
}

// resolveEndpoints issues A and AAAA queries concurrently and coordinates
// the Resolution Delay gate before producing the ordered candidate list.
func (e *Engine) resolveEndpoints(ctx context.Context, host string, port int) ([]Address, error) {
	cfg := e.cfg

	// A child context lets an early decision (for example an immediate
	// IPv6 answer) cancel the still-outstanding family query.
	resolveCtx, cancelResolve := context.WithCancel(ctx)
	defer cancelResolve()

	outcomes := make(chan familyOutcome, 2)
	go func() {
		ips, err := cfg.Resolver.LookupAAAA(resolveCtx, host)
		outcomes <- familyOutcome{family: FamilyIPv6, ips: ips, err: err}
	}()
	go func() {
		ips, err := cfg.Resolver.LookupA(resolveCtx, host)
		outcomes <- familyOutcome{family: FamilyIPv4, ips: ips, err: err}
	}()

	var ipv4, ipv6 []net.IP
	var gotA, gotAAAA bool
	var aErr, aaaaErr error

	var resolutionTimer *time.Timer
	var timerCh <-chan time.Time
	timerArmed := false
	defer func() {
		if resolutionTimer != nil {
			resolutionTimer.Stop()
		}
	}()

	armResolutionTimer := func() {
		if timerArmed {
			return
		}
		timerArmed = true
		resolutionTimer = time.NewTimer(cfg.ResolutionDelay)
		timerCh = resolutionTimer.C
	}

	assemble := func() ([]Address, error) {
		return e.orderCandidates(host, port, ipv6, ipv4, aaaaErr, aErr)
	}

	for {
		select {
		case <-ctx.Done():
			return nil, ctx.Err()
		case <-timerCh:
			// Resolution Delay elapsed before both families reported: proceed
			// with whatever addresses were collected (typically A only).
			return assemble()
		case outcome := <-outcomes:
			switch outcome.family {
			case FamilyIPv6:
				gotAAAA = true
				ipv6 = outcome.ips
				aaaaErr = outcome.err
			case FamilyIPv4:
				gotA = true
				ipv4 = outcome.ips
				aErr = outcome.err
			}

			if gotA && gotAAAA {
				// Both queries have reported; merge and order immediately.
				return assemble()
			}

			// Arm the Resolution Delay when the first usable family answer
			// arrives. The gate gives the concurrently issued other family
			// (in particular AAAA after an A-only start) a short window to
			// arrive; if both queries finish first we return above without
			// waiting. Answers without addresses (NODATA/error) do not arm
			// the gate because there is nothing to dial yet.
			if (len(ipv4) > 0 || len(ipv6) > 0) && !timerArmed {
				armResolutionTimer()
			}
		}
	}
}

// orderCandidates builds the address list and applies RFC 6724 ranking plus
// family alternation.
func (e *Engine) orderCandidates(host string, port int, ipv6, ipv4 []net.IP, aaaaErr, aErr error) ([]Address, error) {
	addresses := make([]Address, 0, len(ipv6)+len(ipv4))
	for _, ip := range ipv6 {
		if ip != nil {
			addresses = append(addresses, Address{IP: ip, Port: port})
		}
	}
	for _, ip := range ipv4 {
		if ip != nil {
			addresses = append(addresses, Address{IP: ip, Port: port})
		}
	}
	if len(addresses) == 0 {
		return nil, &NoAddressesError{Host: host, AError: aErr, AAAAError: aaaaErr}
	}
	return SortAddresses(addresses, e.cfg.MaxSameFamily), nil
}
