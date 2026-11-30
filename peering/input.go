package peering

import (
	"fmt"
	"sort"
	"strings"
)

// ValidationError reports every problem found in an Input, so that a caller
// can log all of them at once instead of fixing one per attempt.
type ValidationError struct {
	Problems []string
}

func (e *ValidationError) Error() string {
	return "peering: invalid input: " + strings.Join(e.Problems, "; ")
}

// Validate checks structural invariants of the input. It deliberately does not
// judge whether peering can succeed: a well-formed input may still peer to
// StateIncomplete.
func (in Input) Validate() error {
	var problems []string
	add := func(format string, args ...interface{}) {
		problems = append(problems, fmt.Sprintf(format, args...))
	}

	if in.Epoch == EpochNone {
		add("epoch must be greater than zero")
	}
	if in.MinSize < 1 {
		add("min_size must be at least 1, got %d", in.MinSize)
	}
	if len(in.Acting) == 0 {
		add("acting set must not be empty")
	}
	seen := make(map[OSDID]bool, len(in.Acting))
	for _, o := range in.Acting {
		if seen[o] {
			add("acting set contains %s twice", o)
		}
		seen[o] = true
	}
	if len(in.Up) > 0 {
		up := make(map[OSDID]bool, len(in.Up))
		for _, o := range in.Up {
			up[o] = true
		}
		for _, o := range in.Acting {
			if !up[o] {
				add("acting set member %s is not in the up set", o)
			}
		}
	}

	prevEnd := EpochNone
	for idx, iv := range in.PastIntervals {
		if iv.Start == iv.End {
			add("past interval %d %s is empty", idx, iv)
		}
		if iv.Start > iv.End {
			add("past interval %d %s has start after end", idx, iv)
		}
		if iv.End > in.Epoch {
			add("past interval %d %s ends after the peering epoch %d", idx, iv, in.Epoch)
		}
		if idx > 0 && iv.Start < prevEnd {
			add("past interval %d %s overlaps or is out of order", idx, iv)
		}
		if len(iv.Acting) == 0 && iv.MaybeWentRW {
			add("past interval %d %s claims maybe-went-rw with an empty acting set", idx, iv)
		}
		prevEnd = iv.End
	}

	for _, osd := range sortedOSDIDs(in.Infos) {
		info := in.Infos[osd]
		if info.LastComplete.After(info.LastUpdate) {
			add("%s last_complete %s is after last_update %s", osd, info.LastComplete, info.LastUpdate)
		}
		if info.LogTail.After(info.LastUpdate) {
			add("%s log_tail %s is after last_update %s", osd, info.LogTail, info.LastUpdate)
		}
		if info.LastEpochStarted > in.Epoch {
			add("%s last_epoch_started %d is after the peering epoch %d", osd, info.LastEpochStarted, in.Epoch)
		}
	}

	for _, osd := range sortedOSDIDs(in.Logs) {
		entries := in.Logs[osd]
		info, haveInfo := in.Infos[osd]
		if !haveInfo {
			add("%s has a log but no pg_info; unreachable OSDs must not report logs", osd)
			continue
		}
		for i, e := range entries {
			if i > 0 && !e.Version.After(entries[i-1].Version) {
				add("%s log is not strictly ordered at %s (previous %s)", osd, e.Version, entries[i-1].Version)
			}
			if e.Version.After(info.LastUpdate) {
				add("%s log entry %s is after last_update %s", osd, e.Version, info.LastUpdate)
			}
			if e.Version.Before(info.LogTail) {
				add("%s log entry %s is before log_tail %s", osd, e.Version, info.LogTail)
			}
			if e.Object == "" {
				add("%s log entry %s has an empty object name", osd, e.Version)
			}
			if e.Op != OpWrite && e.Op != OpDelete {
				add("%s log entry %s has unsupported operation %q", osd, e.Version, e.Op)
			}
		}
	}

	if len(problems) > 0 {
		return &ValidationError{Problems: problems}
	}
	return nil
}

func sortedOSDIDs[V any](m map[OSDID]V) []OSDID {
	out := make([]OSDID, 0, len(m))
	for o := range m {
		out = append(out, o)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// indexLog builds a version->entry index for a log that is already known to be
// strictly ordered.
func indexLog(entries []LogEntry) map[Version]LogEntry {
	out := make(map[Version]LogEntry, len(entries))
	for _, e := range entries {
		out[e.Version] = e
	}
	return out
}

func sortedVersions[V any](m map[Version]V) []Version {
	out := make([]Version, 0, len(m))
	for v := range m {
		out = append(out, v)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Before(out[j]) })
	return out
}
