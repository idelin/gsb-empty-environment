package sched

import (
	"time"

	"prescreen.local/ps-59d261043b/cron"
)

// planMisfire applies the configured recovery policy to the chronologically
// sorted canonical slots inside one pass window. It returns the slots to
// dispatch and the new watermark.
//
//   - SkipAll: dispatch nothing; watermark jumps to the latest missed slot.
//   - FireOnceNow: dispatch only the latest missed slot.
//   - CatchUpAllWithLimit: dispatch all slots when at most limit, otherwise
//     dispatch the oldest limit batch and stop the watermark at the last
//     dispatched slot so subsequent Tick calls drain the remainder.
func planMisfire(policy MisfirePolicy, limit int, slots []cron.Slot) ([]cron.Slot, time.Time) {
	if len(slots) == 0 {
		return nil, time.Time{}
	}
	latest := slots[len(slots)-1].At
	// A single due window is the normal live trigger of a continuously
	// running scheduler (the common steady-state Tick). Misfire policies
	// govern recovery passes that accumulated multiple outstanding windows.
	if len(slots) == 1 {
		return slots, latest
	}
	switch policy {
	case MisfireFireOnceNow:
		return []cron.Slot{slots[len(slots)-1]}, latest
	case MisfireCatchUpAllWithLimit:
		if limit <= 0 {
			limit = DefaultCatchUpLimit
		}
		if len(slots) <= limit {
			return slots, latest
		}
		batch := slots[:limit]
		return batch, batch[len(batch)-1].At
	case MisfireSkipAll, "":
		fallthrough
	default:
		return nil, latest
	}
}
