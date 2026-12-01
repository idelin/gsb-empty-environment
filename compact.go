package mvkv

// Compact discards the history of every revision <= rev and advances the
// compaction watermark. It never removes live key state, so Range and live
// watches keep working; only historical replay of compacted revisions stops
// being available.
//
// Compact returns a *CompactionError (wrapping ErrCompacted) when rev is not
// greater than the current watermark, and ErrFutureRev when rev is beyond the
// current revision. Compacting the current revision is allowed.
func (e *Engine) Compact(rev int64) (int64, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	if rev <= e.compactRev {
		return e.compactRev, e.compacted(rev)
	}
	if rev > e.rev {
		return e.compactRev, ErrFutureRev
	}

	for r := e.compactRev + 1; r <= rev && r < int64(len(e.history)); r++ {
		e.history[r] = nil
	}
	e.compactRev = rev

	// Watchers that needed replay from a now-removed revision cannot be
	// served; terminate them with an explicit compacted response.
	e.cancelWatchersCompacted(rev)
	return e.compactRev, nil
}
