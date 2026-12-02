package mirror

import (
	"fmt"
)

// PlannedSwitchover performs a lossless, planned role reversal:
//
//  1. The current primary closes its active tag at its last entry.
//  2. The secondary replays every tag and journal entry through that close
//     boundary (the new tag's predecessor_entry_tid).
//  3. The secondary verifies the boundary entry is present and promotes.
//  4. The new tag is propagated back to the old primary so both sites are
//     ready for subsequent incremental replication.
//
// If the secondary cannot catch up or its replay detects a fork, no
// promotion occurs and the operation is aborted.
func PlannedSwitchover(primary, secondary *Replica) (*SwitchoverResult, error) {
	if primary == nil || secondary == nil {
		return nil, fmt.Errorf("mirror: nil switchover participant")
	}
	if primary == secondary || primary.siteID == secondary.siteID {
		return nil, ErrSameSite
	}
	if primary.Role() != RolePrimary {
		return nil, fmt.Errorf("%w: %s is not primary", ErrInvalidRole, primary.siteID)
	}
	if secondary.Role() != RoleSecondary {
		return nil, fmt.Errorf("%w: %s is not secondary", ErrInvalidRole, secondary.siteID)
	}

	closed, err := primary.Demote()
	if err != nil {
		return nil, fmt.Errorf("close primary tag: %w", err)
	}
	catchUp := closed.EndEntryTID
	result, err := secondary.ReplicateFrom(primary)
	if err != nil {
		return nil, fmt.Errorf("catch up secondary: %w", err)
	}
	tip, ok := secondary.Tip()
	if !ok {
		return nil, ErrTagChain
	}
	if tip.Key() != closed.Key() {
		return nil, fmt.Errorf("%w: secondary tip %s != closed tag %s",
			ErrNotCaughtUp, tip.Key(), closed.Key())
	}
	endTID, endSite := tip.EffectiveEnd()
	if endTID != catchUp {
		return nil, fmt.Errorf("%w: boundary %s/%d not replayed after %d entries",
			ErrNotCaughtUp, endSite, endTID, result.EntriesApplied)
	}

	newTag, err := secondary.Promote()
	if err != nil {
		return nil, fmt.Errorf("promote secondary: %w", err)
	}
	// Propagate the new tag so the demoted site has the same tip.
	if _, err := primary.ReplicateFrom(secondary); err != nil {
		return nil, fmt.Errorf("propagate new primary tag: %w", err)
	}
	return &SwitchoverResult{
		ClosedTag:        closed,
		CaughtUpEntryTID: catchUp,
		NewPrimary:       secondary.siteID,
		OldPrimary:       primary.siteID,
		NewTag:           newTag,
	}, nil
}

// PlannedFailover is an alias for PlannedSwitchover.
func PlannedFailover(primary, secondary *Replica) (*SwitchoverResult, error) {
	return PlannedSwitchover(primary, secondary)
}

// CatchUp replays from source without changing roles. It is useful before a
// planned promotion when the caller wants to observe the boundary cursor.
func (r *Replica) CatchUp(source *Replica) (ReplicationResult, error) {
	return r.ReplicateFrom(source)
}
