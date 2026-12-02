package mirror

import (
	"errors"
	"fmt"
)

var (
	// ErrSplitBrain is returned whenever replay or writes are blocked by
	// StateSplitBrain. Use errors.Is or errors.As to inspect the fork.
	ErrSplitBrain = errors.New("mirror: split brain; replay is blocked")
	// ErrNotPrimary means an operation that requires a writable primary was
	// invoked on a secondary.
	ErrNotPrimary = errors.New("mirror: replica is not primary")
	// ErrNotSecondary means a promotion or replay was attempted from the
	// wrong role.
	ErrNotSecondary = errors.New("mirror: replica is not secondary")
	// ErrNoOpenTag means there is no open tag to receive a write.
	ErrNoOpenTag = errors.New("mirror: no open tag")
	// ErrTagClosed means the active write tag is closed.
	ErrTagClosed = errors.New("mirror: tag is closed")
	// ErrTagChain indicates malformed predecessor links, cycles, or a
	// non-monotonic tag ID.
	ErrTagChain = errors.New("mirror: invalid tag ancestor chain")
	// ErrNotCaughtUp means the predecessor entry boundary has not been
	// replayed yet, so opening writes would be unsafe.
	ErrNotCaughtUp = errors.New("mirror: secondary has not caught up to predecessor boundary")
	// ErrStaleCommit means a client commit cursor attempted to move
	// backwards or referenced an unknown entry.
	ErrStaleCommit = errors.New("mirror: invalid or non-monotonic commit position")
	// ErrNoSplitBrain means healing was requested when no fork exists.
	ErrNoSplitBrain = errors.New("mirror: no split brain to resolve")
	// ErrReplayBlocked is a compatibility alias for ErrSplitBrain.
	ErrReplayBlocked = ErrSplitBrain
	// ErrInvalidRole/State are used for defensive validation.
	ErrInvalidRole  = errors.New("mirror: invalid role")
	ErrInvalidState = errors.New("mirror: invalid state")
	// ErrSameSite means source and destination are the same replica.
	ErrSameSite = errors.New("mirror: source and destination are the same site")
)

// SplitBrainError carries the exact fork comparison. It unwraps to
// ErrSplitBrain for errors.Is.
type SplitBrainError struct {
	Fork Fork
}

func (e *SplitBrainError) Error() string {
	if e == nil {
		return ErrSplitBrain.Error()
	}
	return fmt.Sprintf("%s: local=%s remote=%s common=%s fork-entry=%s/%d",
		ErrSplitBrain.Error(), e.Fork.LocalSite, e.Fork.RemoteSite,
		e.Fork.CommonTagKey.String(), e.Fork.ForkEntrySiteID,
		e.Fork.ForkEntryTID)
}

func (e *SplitBrainError) Unwrap() error { return ErrSplitBrain }

func splitErr(fork *Fork) error {
	if fork == nil {
		return ErrSplitBrain
	}
	return &SplitBrainError{Fork: *fork}
}
