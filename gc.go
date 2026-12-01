package ssi

// gcLocked reclaims MVCC versions and retired SIREAD predicates that no active
// snapshot or overlapping transaction can need.
//
// The watermark is the oldest active transaction snapshot. For each key the
// newest version at or below the watermark is the oldest version that may be
// read by the oldest active transaction; older chain entries can be removed.
// A committed transaction's predicate locks are retained until every active
// snapshot is at or after its commit sequence, meaning no active transaction
// overlaps that committed reader.
func (e *Engine) gcLocked() {
	watermark := e.watermarkLocked()

	for key, chain := range e.versions {
		visibleIndex := -1
		for index, version := range chain {
			if version.commitSeq <= watermark {
				visibleIndex = index
				break
			}
		}
		if visibleIndex >= 0 && visibleIndex+1 < len(chain) {
			e.versions[key] = chain[:visibleIndex+1]
		}
	}

	for ownerID, locks := range e.predicates {
		if len(locks) == 0 {
			continue
		}
		owner := e.transactions[ownerID]
		if owner == nil || owner.state != StatusCommitted {
			continue
		}
		if len(e.active) == 0 || watermark >= owner.commitSeq {
			delete(e.predicates, ownerID)
		}
	}
}
