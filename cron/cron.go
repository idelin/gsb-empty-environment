// Package cron implements a zero-external-dependency standard five-field cron
// expression parser and a DST-safe schedule calculator.
//
// The expression syntax is the classic Vixie cron five-field format:
//
//	minute hour day-of-month month day-of-week
//
// Each field supports "*", ",", "-" and "/" steps. Month and weekday names
// (JAN..DEC, SUN..SAT, case-insensitive) are accepted. Day-of-month supports
// the month-end modifiers "L" (last day of month) and "L-N" (N days before
// the last day). Day-of-week supports the nth-weekday modifier "DAY#N"
// (for example "FRI#3" is the third Friday of the month). The value 7 in the
// day-of-week field is treated as Sunday (0). "?" is accepted as "*".
//
// When both day-of-month and day-of-week are restricted (neither is "*"),
// the two constraints are combined with OR semantics, matching standard cron.
//
// Time zone handling lives in Schedule: every matching civil wall minute is
// resolved to exactly one canonical absolute instant. Spring-forward gaps use
// an explicit GapPolicy (skip or phase-preserving shift), and fall-back
// ambiguous wall minutes resolve to the first occurrence only, so a repeated
// local time can never produce two triggers.
package cron

import (
	"fmt"
	"sort"
	"strconv"
	"strings"
	"time"
)

// Field bounds for the five cron fields.
const (
	minuteMin = 0
	minuteMax = 59
	hourMin   = 0
	hourMax   = 23
	domMin    = 1
	domMax    = 31
	monthMin  = 1
	monthMax  = 12
	dowMin    = 0
	dowMax    = 7 // 7 is an alias for Sunday (0)
)

var monthNames = map[string]int{
	"jan": 1, "january": 1,
	"feb": 2, "february": 2,
	"mar": 3, "march": 3,
	"apr": 4, "april": 4,
	"may": 5,
	"jun": 6, "june": 6,
	"jul": 7, "july": 7,
	"aug": 8, "august": 8,
	"sep": 9, "sept": 9, "september": 9,
	"oct": 10, "october": 10,
	"nov": 11, "november": 11,
	"dec": 12, "december": 12,
}

var dowNames = map[string]int{
	"sun": 0, "sunday": 0,
	"mon": 1, "monday": 1,
	"tue": 2, "tues": 2, "tuesday": 2,
	"wed": 3, "wednes": 3, "wednesday": 3,
	"thu": 4, "thur": 4, "thurs": 4, "thursday": 4,
	"fri": 5, "friday": 5,
	"sat": 6, "saturday": 6,
}

// Spec is a compiled cron expression. It is safe for concurrent use.
type Spec struct {
	raw string

	minutes   map[int]struct{}
	hours     map[int]struct{}
	months    map[int]struct{}
	minList   []int
	hourList  []int
	monthList []int

	dom domRule
	dow dowRule

	// domStar/dowStar report whether the field was exactly "*" (or "?").
	domStar bool
	dowStar bool
}

// domRule is the compiled day-of-month field.
type domRule struct {
	// days contains explicit numeric day-of-month values (1..31).
	days map[int]struct{}
	// last matches the last day of the month ("L").
	last bool
	// lastOffset matches the day that many days before the last day ("L-N").
	lastOffset int
}

// dowRule is the compiled day-of-week field. Weekdays are canonicalised to
// Sunday=0 .. Saturday=6.
type dowRule struct {
	// weekdays contains plain weekday values.
	weekdays map[int]struct{}
	// nth maps a weekday to its nth occurrence in the month ("FRI#3").
	nth map[int]int
}

// Parse compiles a standard five-field cron expression.
func Parse(expr string) (*Spec, error) {
	fields := strings.Fields(strings.TrimSpace(expr))
	if len(fields) != 5 {
		return nil, fmt.Errorf("cron: expression %q must have exactly 5 fields, got %d", expr, len(fields))
	}

	s := &Spec{raw: expr}

	var err error
	if s.minutes, s.minList, err = parseSimpleField(fields[0], minuteMin, minuteMax, nil); err != nil {
		return nil, fmt.Errorf("minute field: %w", err)
	}
	if s.hours, s.hourList, err = parseSimpleField(fields[1], hourMin, hourMax, nil); err != nil {
		return nil, fmt.Errorf("hour field: %w", err)
	}
	if s.months, s.monthList, err = parseSimpleField(fields[3], monthMin, monthMax, monthNames); err != nil {
		return nil, fmt.Errorf("month field: %w", err)
	}
	if s.dom, s.domStar, err = parseDOMField(fields[2]); err != nil {
		return nil, fmt.Errorf("day-of-month field: %w", err)
	}
	if s.dow, s.dowStar, err = parseDOWField(fields[4]); err != nil {
		return nil, fmt.Errorf("day-of-week field: %w", err)
	}
	return s, nil
}

// Raw returns the original expression text.
func (s *Spec) Raw() string { return s.raw }

func parseSimpleField(field string, min, max int, names map[string]int) (map[int]struct{}, []int, error) {
	set := make(map[int]struct{})
	normalised := strings.ReplaceAll(field, "?", "*")
	for _, item := range strings.Split(normalised, ",") {
		if strings.TrimSpace(item) == "" {
			return nil, nil, fmt.Errorf("empty list item in %q", field)
		}
		if err := parseItem(item, min, max, names, set); err != nil {
			return nil, nil, err
		}
	}
	return set, sortedIntSet(set), nil
}

func parseItem(item string, min, max int, names map[string]int, set map[int]struct{}) error {
	step := 1
	rangePart := item
	if slash := strings.IndexByte(item, '/'); slash >= 0 {
		rangePart = item[:slash]
		stepText := item[slash+1:]
		stepValue, err := strconv.Atoi(stepText)
		if err != nil || stepValue <= 0 {
			return fmt.Errorf("invalid step %q in %q", stepText, item)
		}
		step = stepValue
	}

	var low, high int
	switch {
	case rangePart == "*" || rangePart == "?":
		low, high = min, max
	case strings.Contains(rangePart, "-"):
		parts := strings.SplitN(rangePart, "-", 2)
		a, err := resolveValue(parts[0], names, min, max)
		if err != nil {
			return fmt.Errorf("invalid range start %q: %w", parts[0], err)
		}
		b, err := resolveValue(parts[1], names, min, max)
		if err != nil {
			return fmt.Errorf("invalid range end %q: %w", parts[1], err)
		}
		if a > b {
			return fmt.Errorf("range %q has start %d greater than end %d", rangePart, a, b)
		}
		low, high = a, b
	default:
		value, err := resolveValue(rangePart, names, min, max)
		if err != nil {
			return err
		}
		low, high = value, value
	}

	for value := low; value <= high; value += step {
		if value < min || value > max {
			return fmt.Errorf("value %d out of range [%d,%d] in %q", value, min, max, item)
		}
		set[value] = struct{}{}
	}
	return nil
}

func resolveValue(text string, names map[string]int, min, max int) (int, error) {
	if value, ok := names[strings.ToLower(strings.TrimSpace(text))]; ok {
		return value, nil
	}
	value, err := strconv.Atoi(strings.TrimSpace(text))
	if err != nil {
		return 0, fmt.Errorf("not a number or known name %q", text)
	}
	if value < min || value > max {
		return 0, fmt.Errorf("value %d out of range [%d,%d]", value, min, max)
	}
	return value, nil
}

func parseDOMField(field string) (domRule, bool, error) {
	rule := domRule{days: make(map[int]struct{})}
	normalised := strings.ReplaceAll(field, "?", "*")
	star := normalised == "*"
	for _, item := range strings.Split(normalised, ",") {
		upper := strings.ToUpper(strings.TrimSpace(item))
		switch {
		case upper == "L":
			rule.last = true
		case strings.HasPrefix(upper, "L-"):
			offset, err := strconv.Atoi(upper[2:])
			if err != nil || offset < 0 || offset > 31 {
				return domRule{}, false, fmt.Errorf("invalid month-end modifier %q", item)
			}
			rule.last = true
			rule.lastOffset = offset
		default:
			if err := parseItem(item, domMin, domMax, nil, rule.days); err != nil {
				return domRule{}, false, err
			}
		}
	}
	return rule, star, nil
}

func parseDOWField(field string) (dowRule, bool, error) {
	rule := dowRule{weekdays: make(map[int]struct{}), nth: make(map[int]int)}
	normalised := strings.ReplaceAll(field, "?", "*")
	star := normalised == "*"
	for _, item := range strings.Split(normalised, ",") {
		trimmed := strings.TrimSpace(item)
		if hash := strings.IndexByte(trimmed, '#'); hash >= 0 {
			weekdayText := trimmed[:hash]
			nthText := trimmed[hash+1:]
			weekday, err := resolveValue(weekdayText, dowNames, dowMin, dowMax)
			if err != nil {
				return dowRule{}, false, fmt.Errorf("invalid nth-weekday %q: %w", item, err)
			}
			occurrence, err := strconv.Atoi(nthText)
			if err != nil || occurrence < 1 || occurrence > 5 {
				return dowRule{}, false, fmt.Errorf("nth occurrence must be 1..5 in %q", item)
			}
			rule.nth[weekday%7] = occurrence
			continue
		}
		if err := parseItem(trimmed, dowMin, dowMax, dowNames, rule.weekdays); err != nil {
			return dowRule{}, false, err
		}
	}
	// Canonicalise the alias 7 (Sunday) to 0.
	if _, ok := rule.weekdays[7]; ok {
		delete(rule.weekdays, 7)
		rule.weekdays[0] = struct{}{}
	}
	return rule, star, nil
}

func sortedIntSet(set map[int]struct{}) []int {
	out := make([]int, 0, len(set))
	for value := range set {
		out = append(out, value)
	}
	sort.Ints(out)
	return out
}

// daysInMonth returns the number of days in the given month/year.
func daysInMonth(year int, month time.Month) int {
	return time.Date(year, month+1, 0, 0, 0, 0, 0, time.UTC).Day()
}

// domMatches reports whether the day-of-month rule matches the civil date.
func (r domRule) matches(year int, month time.Month, day int) bool {
	if _, ok := r.days[day]; ok {
		return true
	}
	if r.last {
		lastDay := daysInMonth(year, month)
		if day == lastDay || (r.lastOffset > 0 && day == lastDay-r.lastOffset) {
			return true
		}
	}
	return false
}

// dowMatches reports whether the day-of-week rule matches the civil date.
// weekday is the civil weekday of the date (Sunday=0).
func (r dowRule) matches(day int, weekday time.Weekday) bool {
	if _, ok := r.weekdays[int(weekday)]; ok {
		return true
	}
	if occurrence, ok := r.nth[int(weekday)]; ok {
		if (day-1)/7+1 == occurrence {
			return true
		}
	}
	return false
}

// dayMatches implements the dom/dow union semantics of standard cron.
func (s *Spec) dayMatches(year int, month time.Month, day int, weekday time.Weekday) bool {
	domOK := s.dom.matches(year, month, day)
	dowOK := s.dow.matches(day, weekday)
	switch {
	case s.domStar && s.dowStar:
		return true
	case s.domStar:
		return dowOK
	case s.dowStar:
		return domOK
	default:
		return domOK || dowOK
	}
}

// matchesCivil reports whether the given civil wall fields match the spec.
// All arguments describe a civil date/time independent of any time zone.
func (s *Spec) matchesCivil(year int, month time.Month, day, hour, minute int, weekday time.Weekday) bool {
	if _, ok := s.minutes[minute]; !ok {
		return false
	}
	if _, ok := s.hours[hour]; !ok {
		return false
	}
	if _, ok := s.months[int(month)]; !ok {
		return false
	}
	return s.dayMatches(year, month, day, weekday)
}

// nextCivilAtOrAfter returns the earliest matching civil minute at or after t.
// t is interpreted as a civil container in time.UTC (its location is ignored
// for DST purposes; only its calendar fields matter). The search horizon is
// 100 years, which covers the maximum Gregorian cron gap (February 29 around a
// non-leap century year is at most 8 years).
func (s *Spec) nextCivilAtOrAfter(t time.Time) (time.Time, bool) {
	year0, month0, day0 := t.Date()
	hour0, minute0 := t.Hour(), t.Minute()
	maxYear := year0 + 100

	for year := year0; year <= maxYear; year++ {
		for _, monthValue := range s.monthList {
			month := time.Month(monthValue)
			if year == year0 && monthValue < int(month0) {
				continue
			}
			lastDay := daysInMonth(year, month)
			for day := 1; day <= lastDay; day++ {
				if year == year0 && month == month0 && day < day0 {
					continue
				}
				dateCivil := time.Date(year, month, day, 0, 0, 0, 0, time.UTC)
				if !s.dayMatches(year, month, day, dateCivil.Weekday()) {
					continue
				}
				for _, hour := range s.hourList {
					if year == year0 && month == month0 && day == day0 && hour < hour0 {
						continue
					}
					for _, minute := range s.minList {
						if year == year0 && month == month0 && day == day0 && hour == hour0 && minute < minute0 {
							continue
						}
						candidate := time.Date(year, month, day, hour, minute, 0, 0, time.UTC)
						if !candidate.Before(t) {
							return candidate, true
						}
					}
				}
			}
		}
	}
	return time.Time{}, false
}
