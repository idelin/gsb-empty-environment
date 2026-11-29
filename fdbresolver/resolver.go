package fdbresolver

// Decision is the per-transaction verdict produced by a resolver.
type Decision int

const (
	// Commit means the transaction may install its write conflict ranges.
	Commit Decision = iota
	// Conflict means a read conflict range saw a newer committed write.
	Conflict
	// TooOld means the read version fell outside the retained window.
	TooOld
)

// String renders a Decision for logs and test output.
func (d Decision) String() string {
	switch d {
	case Commit:
		return "COMMIT"
	case Conflict:
		return "CONFLICT"
	case TooOld:
		return "TOO_OLD"
	default:
		return "UNKNOWN"
	}
}

// Range is a half-open byte interval [Begin, End).
type Range struct {
	Begin []byte
	End   []byte
}

// Transaction is one ordered element of a resolver batch.
type Transaction struct {
	ReadVersion         uint64
	ReadConflictRanges  []Range
	WriteConflictRanges []Range
}

// Outcome is the verdict for one input transaction.
type Outcome struct {
	Decision      Decision
	CommitVersion uint64
}

// Resolver is a single-shard, in-memory FoundationDB-style conflict
// resolver. It is safe only for serial use.
type Resolver struct {
	history     *IntervalHistory
	window      uint64
	nextVersion uint64
	minReadable uint64
}

// NewResolver creates a resolver with the given retained version window.
// A zero window selects DefaultWindow.
func NewResolver(window uint64) *Resolver {
	if window == 0 {
		window = DefaultWindow
	}
	return &Resolver{
		history:     NewIntervalHistory(),
		window:      window,
		nextVersion: 1,
		// Read version zero is the database's initial snapshot and remains
		// readable until the first window expiration.
		minReadable: 0,
	}
}

// Window returns the configured retained version window.
func (r *Resolver) Window() uint64 { return r.window }

// MinReadableVersion returns the smallest read version that can still be
// checked against retained history.
func (r *Resolver) MinReadableVersion() uint64 { return r.minReadable }

// NextVersion returns the commit version that the next batch will use.
func (r *Resolver) NextVersion() uint64 { return r.nextVersion }

// Advance moves the resolver to commitVersion, purges expired history and
// advances MinReadableVersion. It never lowers any version. An empty batch
// can therefore still advance the version clock.
func (r *Resolver) Advance(commitVersion uint64) error {
	if commitVersion == 0 {
		return ErrInvalidVersion
	}
	if commitVersion >= r.nextVersion {
		r.nextVersion = commitVersion + 1
	}
	r.advanceWindow(commitVersion)
	return nil
}

func (r *Resolver) advanceWindow(commitVersion uint64) {
	retain := uint64(0)
	if commitVersion > r.window {
		retain = commitVersion - r.window + 1
	}
	if retain > r.minReadable {
		r.minReadable = retain
		r.history.Purge(retain)
	}
}

// validateTransactions checks all ranges before any state is touched.
func validateTransactions(batch []Transaction) error {
	for i := range batch {
		for _, rng := range batch[i].ReadConflictRanges {
			if err := validateRange(rng.Begin, rng.End); err != nil {
				return err
			}
		}
		for _, rng := range batch[i].WriteConflictRanges {
			if err := validateRange(rng.Begin, rng.End); err != nil {
				return err
			}
		}
	}
	return nil
}

// probeShard resolves one ordered transaction stream against global history
// plus a scratch history containing writes reserved earlier in the same
// batch. It performs no global mutation.
func probeShard(
	history *IntervalHistory,
	scratch *IntervalHistory,
	batch []Transaction,
	indexes []int,
	minReadable uint64,
	commitVersion uint64,
) []Outcome {
	outcomes := make([]Outcome, len(batch))
	for _, idx := range indexes {
		txn := &batch[idx]
		outcome := &outcomes[idx]
		if txn.ReadVersion < minReadable {
			outcome.Decision = TooOld
			continue
		}
		conflict := false
		for _, rng := range txn.ReadConflictRanges {
			committed, _ := history.MaxVersion(rng.Begin, rng.End)
			if committed > txn.ReadVersion {
				conflict = true
				break
			}
			staged, _ := scratch.MaxVersion(rng.Begin, rng.End)
			if staged > txn.ReadVersion {
				conflict = true
				break
			}
		}
		if conflict {
			outcome.Decision = Conflict
			continue
		}
		outcome.Decision = Commit
		outcome.CommitVersion = commitVersion
		for _, rng := range txn.WriteConflictRanges {
			// Reservation failure can only be a range validation error, and
			// the whole batch was validated before probing started.
			_ = scratch.AddRange(rng.Begin, rng.End, commitVersion)
		}
	}
	return outcomes
}

// ResolveBatch resolves a batch in order, allocating one fresh commit
// version for every committed transaction.
func (r *Resolver) ResolveBatch(batch []Transaction) ([]Outcome, error) {
	if len(batch) == 0 {
		return []Outcome{}, nil
	}
	if err := validateTransactions(batch); err != nil {
		return nil, err
	}
	commitVersion := r.nextVersion
	outcomes := r.resolveAt(batch, commitVersion)
	r.nextVersion = commitVersion + 1
	r.advanceWindow(commitVersion)
	return outcomes, nil
}

// ResolveBatchAt resolves a batch whose transactions all use the supplied
// commit version. It supports adjacent or shared versions across batches
// without taking ownership of version allocation.
func (r *Resolver) ResolveBatchAt(batch []Transaction, commitVersion uint64) ([]Outcome, error) {
	if commitVersion == 0 {
		return nil, ErrInvalidVersion
	}
	if err := validateTransactions(batch); err != nil {
		return nil, err
	}
	if len(batch) == 0 {
		return []Outcome{}, nil
	}
	outcomes := r.resolveAt(batch, commitVersion)
	if commitVersion >= r.nextVersion {
		r.nextVersion = commitVersion + 1
	}
	r.advanceWindow(commitVersion)
	return outcomes, nil
}

func (r *Resolver) resolveAt(batch []Transaction, commitVersion uint64) []Outcome {
	scratch := NewIntervalHistory()
	indexes := make([]int, len(batch))
	for i := range batch {
		indexes[i] = i
	}
	outcomes := probeShard(r.history, scratch, batch, indexes, r.minReadable, commitVersion)

	// Phase two: install only globally accepted writes into durable history.
	for i := range batch {
		if outcomes[i].Decision != Commit {
			continue
		}
		for _, rng := range batch[i].WriteConflictRanges {
			_ = r.history.AddRange(rng.Begin, rng.End, commitVersion)
		}
	}
	return outcomes
}

// Purge explicitly expires history below MinReadableVersion. Normal batch
// resolution purges automatically; this method supports read-only/idle
// systems.
func (r *Resolver) Purge() bool {
	return r.history.Purge(r.minReadable)
}
