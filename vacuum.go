package pgmvcc

// TupleStatus is the VACUUM classification of a heap tuple.
type TupleStatus uint8

const (
	// DEAD tuples are invisible to every snapshot and may be reclaimed.
	DEAD TupleStatus = iota
	// RECENTLY_DEAD tuples are deleted, but an old snapshot may still see the
	// deletion as in progress.  They must not be removed yet.
	RECENTLY_DEAD
	// LIVE tuples are visible to at least one current or future snapshot.
	LIVE
	// INSERT_IN_PROGRESS tuples were inserted by a transaction that has not
	// completed.  They must not be removed.
	INSERT_IN_PROGRESS
	// DELETE_IN_PROGRESS tuples have an uncommitted xmax.  They must not be
	// removed.
	DELETE_IN_PROGRESS
)

const (
	TupleDead             = DEAD
	TupleRecentlyDead     = RECENTLY_DEAD
	TupleLive             = LIVE
	TupleInsertInProgress = INSERT_IN_PROGRESS
	TupleDeleteInProgress = DELETE_IN_PROGRESS

	TupleStatusDead             = DEAD
	TupleStatusRecentlyDead     = RECENTLY_DEAD
	TupleStatusLive             = LIVE
	TupleStatusInsertInProgress = INSERT_IN_PROGRESS
	TupleStatusDeleteInProgress = DELETE_IN_PROGRESS
)

func (status TupleStatus) String() string {
	switch status {
	case DEAD:
		return "DEAD"
	case RECENTLY_DEAD:
		return "RECENTLY_DEAD"
	case LIVE:
		return "LIVE"
	case INSERT_IN_PROGRESS:
		return "INSERT_IN_PROGRESS"
	case DELETE_IN_PROGRESS:
		return "DELETE_IN_PROGRESS"
	default:
		return "UNKNOWN"
	}
}

// HeapTupleSatisfiesVacuum classifies a tuple for VACUUM.
//
// oldestXmin is the global oldest active snapshot horizon.  A committed
// deletion older than oldestXmin is visible to every snapshot and the tuple is
// DEAD; a committed deletion that is not older is RECENTLY_DEAD.  Lock-only
// xmax values never make a tuple dead.
func HeapTupleSatisfiesVacuum(
	header *HeapTupleHeader,
	oldestXmin TransactionId,
	clog CLOG,
	multiXacts MultiXactStore,
) TupleStatus {
	if header == nil || header.Infomask.Has(XMIN_INVALID) {
		return DEAD
	}

	if !header.IsXminFrozen() {
		switch header.Xmin {
		case InvalidTransactionId:
			return DEAD
		case BootstrapTransactionId:
			// Immortal bootstrap catalog row.
		default:
			status := vacuumXidStatus(header.Xmin, clog)
			switch status {
			case ABORTED:
				return DEAD
			case IN_PROGRESS:
				return INSERT_IN_PROGRESS
			case COMMITTED:
				// Continue to the deletion check.
			default:
				return INSERT_IN_PROGRESS
			}
		}
	}

	return heapTupleVacuumXmaxStatus(header, oldestXmin, clog, multiXacts)
}

func heapTupleVacuumXmaxStatus(
	header *HeapTupleHeader,
	oldestXmin TransactionId,
	clog CLOG,
	multiXacts MultiXactStore,
) TupleStatus {
	if header.Infomask.Has(XMAX_INVALID) ||
		header.Infomask.Has(XMAX_IS_LOCK_ONLY) ||
		header.Xmax == InvalidTransactionId {
		return LIVE
	}

	if header.Infomask.Has(XMAX_IS_MULTI) {
		return multiXactVacuumStatus(header, oldestXmin, clog, multiXacts)
	}

	if header.Xmax == BootstrapTransactionId || header.Xmax == FrozenTransactionId {
		return LIVE
	}

	switch vacuumXidStatus(header.Xmax, clog) {
	case IN_PROGRESS:
		return DELETE_IN_PROGRESS
	case ABORTED:
		return LIVE
	case COMMITTED:
		if XidPrecedes(header.Xmax, oldestXmin) {
			return DEAD
		}
		return RECENTLY_DEAD
	default:
		return LIVE
	}
}

func multiXactVacuumStatus(
	header *HeapTupleHeader,
	oldestXmin TransactionId,
	clog CLOG,
	multiXacts MultiXactStore,
) TupleStatus {
	if multiXacts == nil {
		return LIVE
	}
	members, ok := multiXacts.GetMembers(MultiXactId(header.Xmax))
	if !ok {
		return LIVE
	}

	deleteInProgress := false
	recentlyDead := false
	hasUpdate := false
	for _, member := range members {
		if !member.Xid.IsNormal() || !member.Status.IsUpdate() {
			continue
		}
		hasUpdate = true
		switch vacuumXidStatus(member.Xid, clog) {
		case ABORTED:
			// This updater never happened.
		case IN_PROGRESS:
			deleteInProgress = true
		case COMMITTED:
			if XidPrecedes(member.Xid, oldestXmin) {
				return DEAD
			}
			recentlyDead = true
		default:
			deleteInProgress = true
		}
	}

	if !hasUpdate {
		return LIVE
	}
	if deleteInProgress {
		return DELETE_IN_PROGRESS
	}
	if recentlyDead {
		return RECENTLY_DEAD
	}
	return LIVE
}

// VacuumOptions controls a VACUUM scan.
//
// OldestXmin is the global xmin horizon.  FreezeLimit is the exclusive cutoff
// for VACUUM FREEZE.  MultiXactCutoff and OldestMxact are their MultiXact
// counterparts; a zero value means "not supplied".  ActiveXids and
// ActiveMultiXacts are additional safety fences that the new watermarks must
// never pass, even if a caller supplies a stale horizon.
type VacuumOptions struct {
	OldestXmin       TransactionId
	FreezeLimit      TransactionId
	Freeze           bool
	MultiXactCutoff  MultiXactId
	OldestMxact      MultiXactId
	ActiveXids       []TransactionId
	ActiveMultiXacts []MultiXactId
}

// HeapRelation is the subset of relation state needed by VACUUM.
type HeapRelation struct {
	Name         string
	Tuples       []HeapTuple
	RelFrozenXid TransactionId
	RelMinMXid   MultiXactId
}

// VacuumResult reports the outcome of a VACUUM scan.  Statuses is parallel to
// the relation's input tuple slice; Tuples is the surviving slice.
type VacuumResult struct {
	Tuples          []HeapTuple
	Statuses        []TupleStatus
	Removed         int
	Frozen          int
	Rewritten       int
	NewRelFrozenXid TransactionId
	NewRelMinMXid   MultiXactId
}

// Vacuum scans relation, removes DEAD tuples, performs safe xmax cleanup,
// optionally freezes old committed xmins, and advances the relation's
// relfrozenxid/relminmxid watermarks.  The relation is updated in place.
func Vacuum(
	relation *HeapRelation,
	options VacuumOptions,
	clog CLOG,
	multiXacts MultiXactStore,
) VacuumResult {
	result := VacuumResult{}
	if relation == nil {
		return result
	}

	result.Statuses = make([]TupleStatus, len(relation.Tuples))
	kept := make([]HeapTuple, 0, len(relation.Tuples))

	for index := range relation.Tuples {
		tuple := relation.Tuples[index]
		header := &tuple.Header
		status := HeapTupleSatisfiesVacuum(header, options.OldestXmin, clog, multiXacts)
		result.Statuses[index] = status

		if status == DEAD {
			result.Removed++
			continue
		}

		if header.Infomask.Has(XMIN_FROZEN) && header.Xmin != FrozenTransactionId {
			header.Xmin = FrozenTransactionId
		}
		if options.Freeze && status != INSERT_IN_PROGRESS &&
			vacuumShouldFreeze(header, options.FreezeLimit, clog) {
			header.Freeze()
			result.Frozen++
		}

		if vacuumCleanupXmax(header, options.OldestXmin, clog, multiXacts) {
			result.Rewritten++
		}
		kept = append(kept, tuple)
	}

	relation.Tuples = kept
	relation.RelFrozenXid = vacuumNewRelFrozenXid(relation, options, clog, multiXacts)
	relation.RelMinMXid = vacuumNewRelMinMXid(relation, options, multiXacts)

	result.Tuples = kept
	result.NewRelFrozenXid = relation.RelFrozenXid
	result.NewRelMinMXid = relation.RelMinMXid
	return result
}

// VacuumFreeze is VACUUM with the FREEZE option enabled.
func VacuumFreeze(
	relation *HeapRelation,
	options VacuumOptions,
	clog CLOG,
	multiXacts MultiXactStore,
) VacuumResult {
	options.Freeze = true
	return Vacuum(relation, options, clog, multiXacts)
}

func vacuumShouldFreeze(
	header *HeapTupleHeader,
	freezeLimit TransactionId,
	clog CLOG,
) bool {
	if header.IsXminFrozen() || !freezeLimit.IsNormal() || !header.Xmin.IsNormal() {
		return false
	}
	if !XidPrecedes(header.Xmin, freezeLimit) {
		return false
	}
	return vacuumXidStatus(header.Xmin, clog) == COMMITTED
}

// vacuumCleanupXmax removes stale lock members.  It is deliberately
// conservative: a MultiXact whose member list cannot be resolved is left
// untouched, and a rewrite that would need a new MultiXactId is skipped when
// the store cannot allocate one.
func vacuumCleanupXmax(
	header *HeapTupleHeader,
	oldestXmin TransactionId,
	clog CLOG,
	multiXacts MultiXactStore,
) bool {
	if header == nil || header.Infomask.Has(XMAX_INVALID) ||
		header.Xmax == InvalidTransactionId {
		return false
	}

	if header.Infomask.Has(XMAX_IS_MULTI) {
		return vacuumCleanupMultiXmax(header, oldestXmin, clog, multiXacts)
	}

	if header.Infomask.Has(XMAX_IS_LOCK_ONLY) {
		switch vacuumXidStatus(header.Xmax, clog) {
		case ABORTED:
			header.ClearXmax()
			return true
		case COMMITTED:
			if XidPrecedes(header.Xmax, oldestXmin) {
				header.ClearXmax()
				return true
			}
		}
		return false
	}

	// An aborted non-lock xmax never deleted the tuple; it is safe to clear.
	if vacuumXidStatus(header.Xmax, clog) == ABORTED {
		header.ClearXmax()
		return true
	}
	return false
}

func vacuumCleanupMultiXmax(
	header *HeapTupleHeader,
	oldestXmin TransactionId,
	clog CLOG,
	multiXacts MultiXactStore,
) bool {
	if multiXacts == nil {
		return false
	}
	members, ok := multiXacts.GetMembers(MultiXactId(header.Xmax))
	if !ok {
		return false
	}

	retained := make([]MultiXactMember, 0, len(members))
	dropped := false
	for _, member := range members {
		if !member.Xid.IsNormal() {
			dropped = true
			continue
		}

		switch vacuumXidStatus(member.Xid, clog) {
		case ABORTED:
			dropped = true
			continue
		case IN_PROGRESS:
			retained = append(retained, member)
			continue
		case COMMITTED:
			if member.Status.IsLockOnly() && XidPrecedes(member.Xid, oldestXmin) {
				dropped = true
				continue
			}
			retained = append(retained, member)
			continue
		default:
			retained = append(retained, member)
		}
	}

	if !dropped {
		return false
	}

	switch len(retained) {
	case 0:
		header.ClearXmax()
		return true
	case 1:
		member := retained[0]
		header.Xmax = member.Xid
		header.Cmax = member.CID
		header.Infomask &^= XMAX_IS_MULTI | XMAX_INVALID
		if member.Status.IsLockOnly() {
			header.Infomask |= XMAX_IS_LOCK_ONLY
		} else {
			header.Infomask &^= XMAX_IS_LOCK_ONLY
		}
		return true
	default:
		allocator, canAllocate := multiXacts.(MultiXactAllocator)
		if !canAllocate {
			return false
		}
		mxid := allocator.CreateMultiXact(retained)
		header.Xmax = TransactionId(mxid)
		header.Infomask |= XMAX_IS_MULTI
		return true
	}
}

func vacuumNewRelFrozenXid(
	relation *HeapRelation,
	options VacuumOptions,
	clog CLOG,
	multiXacts MultiXactStore,
) TransactionId {
	candidate := relation.RelFrozenXid

	advanceTo := options.OldestXmin
	if options.Freeze && options.FreezeLimit.IsNormal() {
		advanceTo = options.FreezeLimit
	}
	if advanceTo.IsNormal() &&
		(!candidate.IsNormal() || XidPrecedes(candidate, advanceTo)) {
		candidate = advanceTo
	}

	clamp := func(xid TransactionId) {
		if !xid.IsNormal() {
			return
		}
		if !candidate.IsNormal() || XidPrecedes(xid, candidate) {
			candidate = xid
		}
	}

	for index := range relation.Tuples {
		header := &relation.Tuples[index].Header
		if !header.IsXminFrozen() {
			clamp(header.Xmin)
		}
		if header.Infomask.Has(XMAX_IS_MULTI) {
			if multiXacts == nil {
				continue
			}
			members, ok := multiXacts.GetMembers(MultiXactId(header.Xmax))
			if !ok {
				continue
			}
			for _, member := range members {
				if vacuumXidStatus(member.Xid, clog) == IN_PROGRESS {
					clamp(member.Xid)
				}
			}
			continue
		}
		if header.Xmax.IsNormal() &&
			vacuumXidStatus(header.Xmax, clog) == IN_PROGRESS {
			clamp(header.Xmax)
		}
	}

	for _, xid := range options.ActiveXids {
		clamp(xid)
	}

	// relfrozenxid must never move past the global xmin horizon.
	if options.OldestXmin.IsNormal() &&
		(!candidate.IsNormal() || XidPrecedes(options.OldestXmin, candidate)) {
		candidate = options.OldestXmin
	}
	return candidate
}

func vacuumNewRelMinMXid(
	relation *HeapRelation,
	options VacuumOptions,
	multiXacts MultiXactStore,
) MultiXactId {
	candidate := relation.RelMinMXid

	advanceTo := options.MultiXactCutoff
	if !advanceTo.IsValid() {
		advanceTo = options.OldestMxact
	}
	if advanceTo.IsValid() &&
		(!candidate.IsValid() || MultiXactIdPrecedes(candidate, advanceTo)) {
		candidate = advanceTo
	}

	clamp := func(mxid MultiXactId) {
		if !mxid.IsValid() {
			return
		}
		if !candidate.IsValid() || MultiXactIdPrecedes(mxid, candidate) {
			candidate = mxid
		}
	}

	for index := range relation.Tuples {
		header := &relation.Tuples[index].Header
		if header.Infomask.Has(XMAX_IS_MULTI) {
			clamp(MultiXactId(header.Xmax))
		}
	}
	for _, mxid := range options.ActiveMultiXacts {
		clamp(mxid)
	}

	if options.OldestMxact.IsValid() &&
		(!candidate.IsValid() || MultiXactIdPrecedes(options.OldestMxact, candidate)) {
		candidate = options.OldestMxact
	}
	return candidate
}

func vacuumXidStatus(xid TransactionId, clog CLOG) XidStatus {
	if xid == FrozenTransactionId || xid == BootstrapTransactionId {
		return COMMITTED
	}
	if clog == nil {
		return IN_PROGRESS
	}
	return clog.GetStatus(xid)
}
