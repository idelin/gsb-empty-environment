package zab

import (
	"errors"
	"fmt"
)

// Sentinel errors describe protocol safety and validation failures. Callers can
// use errors.Is to distinguish an invariant violation from a retryable input.
var (
	ErrInvalidArgument        = errors.New("zab: invalid argument")
	ErrConflictZXID           = errors.New("zab: same zxid has different payload")
	ErrNonMonotonicZXID       = errors.New("zab: zxid is not strictly increasing")
	ErrUnknownZXID            = errors.New("zab: unknown zxid")
	ErrTruncateCommitted      = errors.New("zab: refusing to truncate committed transaction")
	ErrNoCommittedLog         = errors.New("zab: leader has no committed log bound")
	ErrQuorum                 = errors.New("zab: quorum not reached")
	ErrStaleEpoch             = errors.New("zab: message from an old epoch is rejected")
	ErrCommittedDivergence    = errors.New("zab: committed log divergence")
	ErrConflictingEpochReport = errors.New("zab: conflicting epoch report")
	ErrUnknownProposal        = errors.New("zab: unknown proposal")
	ErrInvalidSnapshot        = errors.New("zab: invalid snapshot")
)

// CommittedDivergenceError identifies a follower committed history that cannot
// be reconciled with the prospective leader's committed history.
type CommittedDivergenceError struct {
	PeerID string
	ZXID   ZXID
	Reason string
}

func (e *CommittedDivergenceError) Error() string {
	return fmt.Sprintf("zab: committed divergence for peer %q at %s: %s", e.PeerID, e.ZXID, e.Reason)
}

// Unwrap makes errors.Is(err, ErrCommittedDivergence) true.
func (e *CommittedDivergenceError) Unwrap() error {
	return ErrCommittedDivergence
}

func cloneBytes(payload []byte) []byte {
	if payload == nil {
		return nil
	}
	return append([]byte(nil), payload...)
}

func cloneEntries(entries []Entry) []Entry {
	if entries == nil {
		return nil
	}
	cloned := make([]Entry, len(entries))
	for i, entry := range entries {
		cloned[i] = entry.Clone()
	}
	return cloned
}
