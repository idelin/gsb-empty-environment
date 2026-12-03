package ipam

import (
	"net"
	"sort"
)

// ExcludeRange marks an inclusive CIDR block that must never be handed out.
// Typical uses are gateway addresses, static infrastructure reservations and
// blackhole routes.
type ExcludeRange struct {
	// CIDR is an inclusive IP network such as 10.0.0.1/32 or
	// fd00::1000/120.
	CIDR string
}

// Range is one non-contiguous allocatable interval inside a subnet. A
// Config may carry several ranges from different subnets; ranges must not
// overlap each other and each exclusion must stay inside its own range.
type Range struct {
	// Subnet is a canonical CIDR, e.g. 10.0.0.0/24 or fd00::/64.
	Subnet string

	// RangeStart and RangeEnd optionally narrow the allocatable interval
	// to an inclusive sub-slice of the subnet. Empty values default to
	// the subnet network and last address respectively.
	RangeStart string
	RangeEnd   string

	// Gateway is reserved against allocation when non-empty. For IPv4
	// subnets the network (except /31, /32) and directed broadcast
	// addresses are reserved automatically.
	Gateway string

	// Excludes lists blackhole/reservation CIDRs. Overlapping excludes,
	// duplicates and ranges crossing the subnet mask boundary are all
	// rejected at construction time.
	Excludes []ExcludeRange

	// WindowPrefix optionally bounds how far the rotating cursor travels
	// before wrapping. A /24 subnet with WindowPrefix 28 allocates in
	// /28-sized windows so freshly released addresses at the old cursor
	// are not reused until a full rotation. Zero leaves the window equal
	// to the whole range.
	WindowPrefix int
}

// Config builds an Allocator.
type Config struct {
	Ranges []Range
}

// reservedSpan is an inclusive interval of subnet offsets that cannot be
// allocated.
type reservedSpan struct {
	start Uint128
	end   Uint128
}

// addrRange is the validated runtime form of a Range.
type addrRange struct {
	index     int
	sub       *subnet
	start     Uint128 // inclusive offset
	end       Uint128 // inclusive offset
	length    Uint128 // end-start+1
	window    Uint128 // rotation window size in addresses
	reserved  []reservedSpan
	used      *bitmap
	cursor    Uint128 // next scan offset, relative to start
	windowIdx Uint128 // current rotation window index
}

// buildRange validates one configured range and turns it into runtime form.
func buildRange(cfg Range, index int) (*addrRange, error) {
	if cfg.Subnet == "" {
		return nil, configError(index, "Subnet is required")
	}
	sub, err := parseSubnet(cfg.Subnet)
	if err != nil {
		return nil, wrapConfigError(index, "invalid Subnet", err)
	}

	start := Zero128()
	if cfg.RangeStart != "" {
		ip := net.ParseIP(cfg.RangeStart)
		if ip == nil {
			return nil, configError(index, "invalid RangeStart")
		}
		start, err = sub.offsetOf(ip)
		if err != nil {
			return nil, wrapConfigError(index, "RangeStart outside subnet", err)
		}
	}

	end, underflow := sub.size.Sub(U128From64(1))
	if underflow {
		return nil, configError(index, "subnet has no allocatable address")
	}
	if cfg.RangeEnd != "" {
		ip := net.ParseIP(cfg.RangeEnd)
		if ip == nil {
			return nil, configError(index, "invalid RangeEnd")
		}
		end, err = sub.offsetOf(ip)
		if err != nil {
			return nil, wrapConfigError(index, "RangeEnd outside subnet", err)
		}
	}
	if start.Cmp(end) > 0 {
		return nil, configError(index, "RangeStart must not be greater than RangeEnd")
	}

	length, overflow := end.Sub(start)
	if overflow {
		return nil, configError(index, "range length underflow")
	}
	length, overflow = length.Add(U128From64(1))
	if overflow {
		return nil, configError(index, "range length exceeds 128 bits")
	}

	r := &addrRange{
		index:  index,
		sub:    sub,
		start:  start,
		end:    end,
		length: length,
		window: length,
		used:   newBitmap(),
	}

	if err := r.buildReserved(cfg); err != nil {
		return nil, err
	}
	if err := r.configureWindow(cfg); err != nil {
		return nil, err
	}
	return r, nil
}

// buildReserved assembles the full sorted, overlap-checked exclusion list.
func (r *addrRange) buildReserved(cfg Range) error {
	spans := make([]reservedSpan, 0, len(cfg.Excludes)+2)

	// IPv4 network/broadcast reservations. /31 and /32 networks have no
	// usable-host convention worth enforcing.
	if r.sub.family == FamilyIPv4 && r.sub.hostBits >= 2 {
		network := Zero128()
		if r.containsOffset(network) {
			spans = append(spans, reservedSpan{start: network, end: network})
		}
		if bcast, ok := r.sub.broadcastOffset(); ok && r.containsOffset(bcast) {
			spans = append(spans, reservedSpan{start: bcast, end: bcast})
		}
	}

	if cfg.Gateway != "" {
		gw := net.ParseIP(cfg.Gateway)
		if gw == nil {
			return configError(r.index, "invalid Gateway")
		}
		offset, err := r.sub.offsetOf(gw)
		if err != nil {
			return wrapConfigError(r.index, "Gateway outside subnet", err)
		}
		if !r.containsOffset(offset) {
			return configError(r.index, "Gateway is outside RangeStart/RangeEnd")
		}
		spans = append(spans, reservedSpan{start: offset, end: offset})
	}

	for exIndex, ex := range cfg.Excludes {
		ip, ipnet, err := net.ParseCIDR(ex.CIDR)
		if err != nil {
			return wrapConfigError(r.index, "invalid Excludes["+itoa(exIndex)+"]", err)
		}
		if ParseFamily(ip) != r.sub.family {
			return configError(r.index, "Excludes["+itoa(exIndex)+"] address family mismatch")
		}
		exBase, err := r.sub.offsetOf(ipnet.IP)
		if err != nil {
			return wrapConfigError(r.index, "Excludes["+itoa(exIndex)+"] outside subnet", err)
		}
		ones, bits := ipnet.Mask.Size()
		exHostBits := uint(bits - ones)
		if exHostBits >= 128 {
			return configError(r.index, "Excludes["+itoa(exIndex)+"] spans the full address space")
		}
		exSize := U128From64(1).Lsh(exHostBits)
		last, overflow := exBase.Add(exSize)
		if overflow {
			return configError(r.index, "Excludes["+itoa(exIndex)+"] overflows subnet")
		}
		last, underflow := last.Sub(U128From64(1))
		if underflow {
			return configError(r.index, "Excludes["+itoa(exIndex)+"] is empty")
		}
		// The mask-aligned network must be inside the subnet; the last
		// address must also stay inside both subnet and range bounds.
		if !r.sub.contains(last) || !r.containsOffset(exBase) || !r.containsOffset(last) {
			return configError(r.index, "Excludes["+itoa(exIndex)+"] crosses RangeStart/RangeEnd or subnet boundary")
		}
		spans = append(spans, reservedSpan{start: exBase, end: last})
	}

	sort.Slice(spans, func(i, j int) bool {
		return spans[i].start.Cmp(spans[j].start) < 0
	})
	for i := 1; i < len(spans); i++ {
		// Only genuine overlap (including exact duplicates) is rejected;
		// adjacent spans such as two consecutive /30s remain legal.
		if spans[i].start.Cmp(spans[i-1].end) <= 0 {
			return configError(r.index, "overlapping Exclude Ranges detected")
		}
	}
	r.reserved = spans
	return nil
}

func (r *addrRange) configureWindow(cfg Range) error {
	if cfg.WindowPrefix == 0 {
		return nil
	}
	maskBits, totalBits := r.sub.ipnet.Mask.Size()
	if cfg.WindowPrefix < maskBits || cfg.WindowPrefix > totalBits {
		return configError(r.index, "WindowPrefix must lie between the subnet prefix length and the address width")
	}
	windowHostBits := uint(totalBits - cfg.WindowPrefix)
	if windowHostBits >= 128 {
		return configError(r.index, "WindowPrefix spans the full address space")
	}
	r.window = U128From64(1).Lsh(windowHostBits)
	if r.window.Cmp(r.length) > 0 {
		r.window = r.length
	}
	return nil
}

// containsOffset reports whether an absolute subnet offset is inside the
// configured inclusive interval.
func (r *addrRange) containsOffset(offset Uint128) bool {
	return offset.Cmp(r.start) >= 0 && offset.Cmp(r.end) <= 0
}

// isReserved binary-searches the sorted exclusion spans.
func (r *addrRange) isReserved(offset Uint128) bool {
	spans := r.reserved
	i := sort.Search(len(spans), func(i int) bool {
		return spans[i].end.Cmp(offset) >= 0
	})
	return i < len(spans) && offset.Cmp(spans[i].start) >= 0 && offset.Cmp(spans[i].end) <= 0
}

// windowCount returns ceil(length/window).
func (r *addrRange) windowCount() Uint128 {
	count, ok := r.length.Div(r.window)
	if !ok {
		return U128From64(1)
	}
	remainder, _ := r.length.Rem(r.window)
	if !remainder.IsZero() {
		count, _ = count.Inc()
	}
	return count
}

// validateRangesOverlap rejects overlapping allocatable intervals across
// the whole config, including same-family ranges from different CIDRs.
func validateRangesOverlap(ranges []*addrRange) error {
	type interval struct {
		family   IPFamily
		firstAbs Uint128
		lastAbs  Uint128
		rangeIdx int
	}
	intervals := make([]interval, 0, len(ranges))
	for _, r := range ranges {
		first, overflow := r.sub.base.Add(r.start)
		if overflow {
			return configError(r.index, "absolute range start overflows 128 bits")
		}
		last, overflow := r.sub.base.Add(r.end)
		if overflow {
			return configError(r.index, "absolute range end overflows 128 bits")
		}
		intervals = append(intervals, interval{
			family:   r.sub.family,
			firstAbs: first,
			lastAbs:  last,
			rangeIdx: r.index,
		})
	}
	sort.Slice(intervals, func(i, j int) bool {
		if intervals[i].family != intervals[j].family {
			return intervals[i].family < intervals[j].family
		}
		return intervals[i].firstAbs.Cmp(intervals[j].firstAbs) < 0
	})
	for i := 1; i < len(intervals); i++ {
		a, b := intervals[i-1], intervals[i]
		if a.family != b.family {
			continue
		}
		// Absolute 128-bit ordering makes containment between mask-aligned
		// subnets of the same family a normal interval intersection too.
		if b.firstAbs.Cmp(a.lastAbs) <= 0 {
			return configError(-1, "configured Ranges overlap each other")
		}
	}
	return nil
}
