package cron

import (
	"sort"
	"time"
	_ "time/tzdata" // Embed the IANA database so LoadLocation works without system zoneinfo.
)

// GapPolicy defines how a cron wall minute that does not exist because of a
// spring-forward DST jump is handled.
type GapPolicy int

const (
	// GapShift postpones the nonexistent wall minute by the length of the DST
	// gap to the equivalent valid instant after the jump. For example, in
	// America/New_York on 2026-03-08 the wall time 02:30 does not exist
	// (clocks jump 02:00 -> 03:00); with GapShift it resolves to 03:30 EDT,
	// i.e. 2026-03-08T07:30:00Z. Distinct gap minutes keep their relative
	// offset and therefore remain distinct slots.
	GapShift GapPolicy = iota
	// GapSkip drops the nonexistent slot: that trigger is simply skipped and
	// the next valid cron minute is used.
	GapSkip
)

// SlotKind describes how a civil slot was resolved to an absolute instant.
type SlotKind int

const (
	// SlotNormal is an unambiguous, existing wall minute.
	SlotNormal SlotKind = iota
	// SlotAmbiguousFirst is a fall-back repeated wall minute; the first
	// occurrence (the pre-transition offset) is the canonical trigger.
	SlotAmbiguousFirst
	// SlotGapShifted is a spring-gap nonexistent minute shifted by GapShift.
	SlotGapShifted
)

// Slot is one canonical trigger occurrence. At is the single absolute instant
// used as the (jobID, scheduledTime) lease key.
type Slot struct {
	At   time.Time
	Kind SlotKind
}

// Schedule binds a compiled cron expression to an IANA location and a DST gap
// policy. A Schedule is safe for concurrent use.
type Schedule struct {
	Expr     string
	Location *time.Location
	Gap      GapPolicy
	spec     *Spec
}

// NewSchedule parses expr and binds it to loc. A nil location defaults to UTC.
func NewSchedule(expr string, loc *time.Location, gap GapPolicy) (*Schedule, error) {
	spec, err := Parse(expr)
	if err != nil {
		return nil, err
	}
	if loc == nil {
		loc = time.UTC
	}
	return &Schedule{Expr: expr, Location: loc, Gap: gap, spec: spec}, nil
}

// MustNewSchedule is NewSchedule that panics on error; intended for tests and
// static configuration.
func MustNewSchedule(expr string, loc *time.Location, gap GapPolicy) *Schedule {
	schedule, err := NewSchedule(expr, loc, gap)
	if err != nil {
		panic(err)
	}
	return schedule
}

// Spec returns the compiled expression.
func (s *Schedule) Spec() *Spec { return s.spec }

// Next returns the earliest canonical slot instant strictly after after.
// The returned time is always in UTC. A nonexistent gap slot is handled
// according to the schedule's GapPolicy; an ambiguous fall-back slot is
// canonicalised to its first occurrence.
func (s *Schedule) Next(after time.Time) (time.Time, bool) {
	localAfter := after.In(s.Location)
	startCivil := time.Date(
		localAfter.Year(), localAfter.Month(), localAfter.Day(),
		localAfter.Hour(), localAfter.Minute(), 0, 0, time.UTC,
	)

	for guard := 0; guard < 1_000_000; guard++ {
		civil, ok := s.spec.nextCivilAtOrAfter(startCivil)
		if !ok {
			return time.Time{}, false
		}
		resolved := s.resolveCivil(civil)
		if !resolved.ok {
			startCivil = civil.Add(time.Minute)
			continue
		}
		if resolved.at.After(after) {
			return resolved.at.UTC(), true
		}
		startCivil = civil.Add(time.Minute)
	}
	return time.Time{}, false
}

// SlotsBetween returns all canonical slots with start < At <= end, sorted by
// At. Civil candidate enumeration is widened by a day on each side so that
// offset/DST mapping can never hide a boundary slot; results are filtered by
// the canonical instant interval and de-duplicated by canonical instant
// (two civil minutes can theoretically map to the same instant around a gap
// shift; the (jobID, scheduledTime) unique key requires one slot per instant).
func (s *Schedule) SlotsBetween(start, end time.Time) []Slot {
	if end.Before(start) {
		return nil
	}
	startLocal := start.In(s.Location)
	endLocal := end.In(s.Location)
	civilStart := time.Date(
		startLocal.Year(), startLocal.Month(), startLocal.Day(),
		startLocal.Hour(), startLocal.Minute(), 0, 0, time.UTC,
	).Add(-26 * time.Hour)
	civilEnd := time.Date(
		endLocal.Year(), endLocal.Month(), endLocal.Day(),
		endLocal.Hour(), endLocal.Minute(), 0, 0, time.UTC,
	).Add(26 * time.Hour)

	seen := make(map[int64]struct{})
	var slots []Slot
	cursor := civilStart
	for {
		civil, ok := s.spec.nextCivilAtOrAfter(cursor)
		if !ok || civil.After(civilEnd) {
			break
		}
		if resolved := s.resolveCivil(civil); resolved.ok {
			at := resolved.at.UTC()
			if at.After(start) && !at.After(end) {
				key := at.UnixNano()
				if _, duplicate := seen[key]; !duplicate {
					seen[key] = struct{}{}
					slots = append(slots, Slot{At: at, Kind: resolved.kind})
				}
			}
		}
		cursor = civil.Add(time.Minute)
	}
	sort.Slice(slots, func(i, j int) bool { return slots[i].At.Before(slots[j].At) })
	return slots
}

type resolvedSlot struct {
	at   time.Time
	kind SlotKind
	ok   bool
}

// resolveCivil maps a civil wall minute (calendar fields held in a UTC
// container) to its canonical absolute instant in s.Location.
//
// The fast path tries the zone offsets observed at probes bracketing the
// candidate and accepts only self-consistent mappings (computed instant, when
// rendered in the zone, reproduces the exact civil minute). This naturally
// distinguishes normal, ambiguous (two self-consistent mappings -> earliest is
// canonical) and gap (zero mappings) minutes. A minute-grid scan is used as a
// universal fallback for exotic sub-minute historical offsets.
func (s *Schedule) resolveCivil(civil time.Time) resolvedSlot {
	year, month, day := civil.Date()
	hour, minute := civil.Hour(), civil.Minute()
	location := s.Location

	wallNumeric := time.Date(year, month, day, hour, minute, 0, 0, time.UTC)

	probeInstants := []time.Time{
		wallNumeric.Add(-16 * time.Hour),
		wallNumeric.Add(-6 * time.Hour),
		wallNumeric,
		wallNumeric.Add(6 * time.Hour),
		wallNumeric.Add(16 * time.Hour),
	}
	offsetSet := make(map[int]struct{})
	for _, probe := range probeInstants {
		_, offset := probe.In(location).Zone()
		offsetSet[offset] = struct{}{}
	}

	var matches []time.Time
	for offset := range offsetSet {
		instant := wallNumeric.Add(-time.Duration(offset) * time.Second)
		rendered := instant.In(location)
		if rendered.Year() == year && rendered.Month() == month && rendered.Day() == day &&
			rendered.Hour() == hour && rendered.Minute() == minute && rendered.Second() == 0 {
			matches = append(matches, instant.UTC())
		}
	}

	switch len(matches) {
	case 1:
		return resolvedSlot{at: matches[0], kind: SlotNormal, ok: true}
	case 2:
		sort.Slice(matches, func(i, j int) bool { return matches[i].Before(matches[j]) })
		return resolvedSlot{at: matches[0], kind: SlotAmbiguousFirst, ok: true}
	default:
		return s.resolveGapByScan(year, month, day, hour, minute, wallNumeric)
	}
}

// resolveGapByScan scans the UTC minute grid over a window covering the whole
// candidate local day. If the wall minute exists (fast path missed it due to
// unusual offsets) it applies the same first-occurrence rule. Otherwise the
// minute is in a spring-forward gap and GapPolicy decides.
func (s *Schedule) resolveGapByScan(year int, month time.Month, day, hour, minute int, wallNumeric time.Time) resolvedSlot {
	location := s.Location
	midnight := time.Date(year, month, day, 0, 0, 0, 0, time.UTC)
	scanStart := midnight.Add(-16 * time.Hour)
	scanEnd := midnight.Add(37 * time.Hour)

	var wallMatches []time.Time
	firstOffset, lastOffset := 0, 0
	sampled := false
	for instant := scanStart.Truncate(time.Minute); !instant.After(scanEnd); instant = instant.Add(time.Minute) {
		rendered := instant.In(location)
		_, offset := rendered.Zone()
		if !sampled {
			firstOffset = offset
			sampled = true
		}
		lastOffset = offset
		if rendered.Year() == year && rendered.Month() == month && rendered.Day() == day &&
			rendered.Hour() == hour && rendered.Minute() == minute {
			wallMatches = append(wallMatches, instant.UTC())
		}
	}

	if len(wallMatches) > 0 {
		sort.Slice(wallMatches, func(i, j int) bool { return wallMatches[i].Before(wallMatches[j]) })
		kind := SlotNormal
		if len(wallMatches) >= 2 {
			kind = SlotAmbiguousFirst
		}
		return resolvedSlot{at: wallMatches[0], kind: kind, ok: true}
	}

	if s.Gap == GapSkip {
		return resolvedSlot{ok: false}
	}

	// GapShift: the offset increases across the spring jump. The gap length is
	// the offset delta; move the civil minute forward by that delta and resolve
	// it with the post-transition offset.
	gapSeconds := lastOffset - firstOffset
	if gapSeconds > 0 {
		shiftedWall := wallNumeric.Add(time.Duration(gapSeconds) * time.Second)
		postOffset := lastOffset
		instant := shiftedWall.Add(-time.Duration(postOffset) * time.Second)
		rendered := instant.In(location)
		if rendered.Year() == shiftedWall.Year() && rendered.Month() == shiftedWall.Month() &&
			rendered.Day() == shiftedWall.Day() && rendered.Hour() == shiftedWall.Hour() &&
			rendered.Minute() == shiftedWall.Minute() {
			return resolvedSlot{at: instant.UTC(), kind: SlotGapShifted, ok: true}
		}
	}

	// Defensive fallback: first valid wall minute strictly after the missing
	// minute (the literal "first valid moment after the jump" definition).
	for instant := wallNumeric.Add(time.Minute); !instant.After(scanEnd); instant = instant.Add(time.Minute) {
		rendered := instant.In(location)
		if rendered.Day() == day && rendered.Month() == month && rendered.Year() == year {
			return resolvedSlot{at: instant.UTC(), kind: SlotGapShifted, ok: true}
		}
	}
	return resolvedSlot{ok: false}
}
