package ipam

// allocateDynamic returns a free relative offset using rotating-window,
// cursor-driven "cold address first" allocation.
//
// The range is split into fixed-size windows. Allocation starts at the
// cursor inside the current window and scans to the window end, then wraps
// back to the window start so a full window is exhausted before the cursor
// advances. After a complete rotation the earliest-released addresses are
// only reused once every later window has been visited, which keeps freshly
// freed IPs away from immediate reuse and limits ARP/neighbor-cache churn.
func (r *addrRange) allocateDynamic() (Uint128, bool) {
	totalWindows := r.windowCount()
	if totalWindows.IsZero() {
		return Uint128{}, false
	}
	lengthLast, underflow := r.length.Sub(U128From64(1))
	if underflow {
		return Uint128{}, false
	}

	windowIdx := r.windowIdx
	for windowStep := Zero128(); windowStep.Cmp(totalWindows) < 0; windowStep, _ = windowStep.Inc() {
		winStart, overflow := windowIdx.Mul(r.window)
		if overflow {
			windowIdx = nextWindow(windowIdx, totalWindows)
			continue
		}
		winLast, overflow := winStart.Add(r.window)
		if overflow {
			winLast = lengthLast
		} else {
			winLast, _ = winLast.Sub(U128From64(1))
			if winLast.Cmp(lengthLast) > 0 {
				winLast = lengthLast
			}
		}

		scanFrom := winStart
		if windowIdx.Equals(r.windowIdx) && r.cursor.Cmp(winStart) >= 0 && r.cursor.Cmp(winLast) <= 0 {
			scanFrom = r.cursor
		}

		// Phase 1: from the cursor to the end of the window.
		if rel, ok := r.scanWindow(scanFrom, winLast); ok {
			r.commitAllocation(rel, winStart, totalWindows)
			return rel, true
		}
		// Phase 2: wrap inside the same window to cover offsets before
		// the cursor.
		if scanFrom.Cmp(winStart) > 0 {
			if rel, ok := r.scanWindow(winStart, scanFrom); ok {
				r.commitAllocation(rel, winStart, totalWindows)
				return rel, true
			}
		}
		windowIdx = nextWindow(windowIdx, totalWindows)
	}
	return Uint128{}, false
}

// scanWindow walks the inclusive relative interval [from, to] and returns
// the first offset that is neither used nor reserved.
func (r *addrRange) scanWindow(from, to Uint128) (Uint128, bool) {
	if from.Cmp(to) > 0 {
		return Uint128{}, false
	}
	count, overflow := to.Sub(from)
	if overflow {
		return Uint128{}, false
	}
	count, _ = count.Inc()

	rel := from
	for step := Zero128(); step.Cmp(count) < 0; step, _ = step.Inc() {
		absolute, overflow := r.start.Add(rel)
		if !overflow && !r.used.test(absolute) && !r.isReserved(absolute) {
			return rel, true
		}
		next, overflow := rel.Inc()
		if overflow {
			break
		}
		rel = next
	}
	return Uint128{}, false
}

// commitAllocation marks the offset used and advances the cursor/window.
func (r *addrRange) commitAllocation(rel, winStart, totalWindows Uint128) {
	absolute, overflow := r.start.Add(rel)
	if overflow {
		return
	}
	if !r.used.set(absolute) {
		return
	}
	nextRel, overflow := rel.Inc()
	winLast, _ := winStart.Add(r.window)
	winLast, _ = winLast.Sub(U128From64(1))
	lengthLast, underflow := r.length.Sub(U128From64(1))
	if underflow {
		lengthLast = winLast
	}
	if winLast.Cmp(lengthLast) > 0 {
		winLast = lengthLast
	}
	if overflow || nextRel.Cmp(winLast) > 0 {
		// Window exhausted: rotate to the next window and reset the
		// cursor at its first offset.
		r.windowIdx = nextWindow(r.windowIdx, totalWindows)
		newStart, mulOverflow := r.windowIdx.Mul(r.window)
		if mulOverflow || newStart.Cmp(r.length) >= 0 {
			r.cursor = Zero128()
			r.windowIdx = Zero128()
		} else {
			r.cursor = newStart
		}
		return
	}
	r.cursor = nextRel
}

func nextWindow(current, total Uint128) Uint128 {
	next, overflow := current.Inc()
	if overflow || next.Cmp(total) >= 0 {
		return Zero128()
	}
	return next
}

// allocateStatic atomically reserves an explicit absolute subnet offset.
// The bitmap test-and-set makes concurrent attempts by different
// containers fail with ErrIPInUse under the allocator lock.
func (r *addrRange) allocateStatic(absolute Uint128) error {
	if !r.containsOffset(absolute) {
		return ErrOutOfRange
	}
	if r.isReserved(absolute) {
		return ErrIPReserved
	}
	if !r.used.set(absolute) {
		return ErrIPInUse
	}
	return nil
}

// release clears one absolute offset and reports whether it was held.
func (r *addrRange) release(absolute Uint128) bool {
	return r.used.clear(absolute)
}
