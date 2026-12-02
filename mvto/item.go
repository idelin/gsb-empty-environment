package mvto

// itemState owns the version chain for one key. Versions are kept in
// ascending WTS order with at most one version per transaction.
type itemState struct {
	versions []*version
}

// insertionIndex returns the position at which a version with wts belongs.
// If a version with the same WTS exists, its index is returned.
func (it *itemState) insertionIndex(wts Timestamp) int {
	lo, hi := 0, len(it.versions)
	for lo < hi {
		mid := int(uint(lo+hi) >> 1)
		if it.versions[mid].wts < wts {
			lo = mid + 1
		} else {
			hi = mid
		}
	}
	return lo
}

// visibleIndex returns the index of the newest version with WTS <= ts, or -1.
func (it *itemState) visibleIndex(ts Timestamp) int {
	lo, hi := 0, len(it.versions)
	for lo < hi {
		mid := int(uint(lo+hi) >> 1)
		if it.versions[mid].wts <= ts {
			lo = mid + 1
		} else {
			hi = mid
		}
	}
	return lo - 1
}

func (it *itemState) insert(v *version) {
	i := it.insertionIndex(v.wts)
	if i < len(it.versions) && it.versions[i].wts == v.wts {
		it.versions[i] = v
		return
	}
	it.versions = append(it.versions, nil)
	copy(it.versions[i+1:], it.versions[i:])
	it.versions[i] = v
}

func (it *itemState) remove(v *version) bool {
	for i, candidate := range it.versions {
		if candidate == v {
			copy(it.versions[i:], it.versions[i+1:])
			it.versions[len(it.versions)-1] = nil
			it.versions = it.versions[:len(it.versions)-1]
			return true
		}
	}
	return false
}
