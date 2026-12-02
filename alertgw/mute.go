package alertgw

import (
	"sort"
	"time"
)

// TimeWindow is an absolute mute window [Start, End).
type TimeWindow struct {
	Start time.Time
	End   time.Time
}

// MuteInterval is a Mute Time Interval definition. At least one of Windows
// (absolute ranges) or the daily/weekly recurring range (StartMinute and
// EndMinute, minutes since midnight in the clock's location) is active.
// A recurring range with StartMinute > EndMinute crosses midnight. An
// empty Weekdays list means every day of the week.
type MuteInterval struct {
	Name        string
	Weekdays    []time.Weekday
	StartMinute int
	EndMinute   int
	Windows     []TimeWindow
}

// ActiveAt reports whether the interval mutes notifications at t.
func (mi MuteInterval) ActiveAt(t time.Time) bool {
	for _, w := range mi.Windows {
		if !w.Start.IsZero() && !w.End.IsZero() && !t.Before(w.Start) && t.Before(w.End) {
			return true
		}
	}
	return mi.dailyActive(t)
}

func (mi MuteInterval) dailyActive(t time.Time) bool {
	if mi.StartMinute < 0 || mi.EndMinute < 0 || mi.StartMinute >= 1440 || mi.EndMinute > 1440 ||
		mi.StartMinute == mi.EndMinute {
		return false
	}
	current := t.Hour()*60 + t.Minute()
	if mi.StartMinute < mi.EndMinute {
		if current < mi.StartMinute || current >= mi.EndMinute {
			return false
		}
		return weekdayAllowed(mi.Weekdays, t.Weekday())
	}
	// Overnight range [StartMinute, 24:00) ∪ [0, EndMinute).
	if current >= mi.StartMinute {
		return weekdayAllowed(mi.Weekdays, t.Weekday())
	}
	if current < mi.EndMinute {
		return weekdayAllowed(mi.Weekdays, previousWeekday(t.Weekday()))
	}
	return false
}

// NextEnd returns the first time at or after t at which an active interval
// becomes inactive. It returns the zero time when the interval is not
// active at t or no boundary can be computed.
func (mi MuteInterval) NextEnd(t time.Time) time.Time {
	var ends []time.Time
	for _, w := range mi.Windows {
		if !w.Start.IsZero() && !w.End.IsZero() && !t.Before(w.Start) && t.Before(w.End) {
			ends = append(ends, w.End)
		}
	}
	if mi.dailyActive(t) {
		loc := t.Location()
		dayStart := time.Date(t.Year(), t.Month(), t.Day(), 0, 0, 0, 0, loc)
		current := t.Hour()*60 + t.Minute()
		if mi.StartMinute < mi.EndMinute {
			ends = append(ends, dayStart.Add(time.Duration(mi.EndMinute)*time.Minute))
		} else if current >= mi.StartMinute {
			ends = append(ends, dayStart.Add(24*time.Hour).Add(time.Duration(mi.EndMinute)*time.Minute))
		} else {
			ends = append(ends, dayStart.Add(time.Duration(mi.EndMinute)*time.Minute))
		}
	}
	if len(ends) == 0 {
		return time.Time{}
	}
	sort.Slice(ends, func(i, j int) bool { return ends[i].Before(ends[j]) })
	return ends[0]
}

// EarliestMuteEnd returns the earliest deactivation boundary among the
// intervals active at t, or the zero time when none is active.
func EarliestMuteEnd(intervals []MuteInterval, t time.Time) time.Time {
	var earliest time.Time
	for _, mi := range intervals {
		if !mi.ActiveAt(t) {
			continue
		}
		if end := mi.NextEnd(t); !end.IsZero() && (earliest.IsZero() || end.Before(earliest)) {
			earliest = end
		}
	}
	return earliest
}

func weekdayAllowed(weekdays []time.Weekday, day time.Weekday) bool {
	if len(weekdays) == 0 {
		return true
	}
	for _, wd := range weekdays {
		if wd == day {
			return true
		}
	}
	return false
}

func previousWeekday(day time.Weekday) time.Weekday {
	if day == time.Sunday {
		return time.Saturday
	}
	return day - 1
}
