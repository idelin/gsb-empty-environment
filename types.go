package mirror

import (
	"bytes"
	"fmt"
	"time"
)

// Role is the writable role of a replica.
type Role string

const (
	RolePrimary   Role = "PRIMARY"
	RoleSecondary Role = "SECONDARY"
)

// Short aliases for callers that prefer concise constant names.
const (
	Primary   = RolePrimary
	Secondary = RoleSecondary
)

// State is the operational state of a replica.
type State string

const (
	// StateActive means that the replica may perform its normal role.
	StateActive State = "ACTIVE"
	// StateDemoted means that a former primary has been demoted and is
	// waiting for a new primary to open the next tag.
	StateDemoted State = "DEMOTED"
	// StateSplitBrain means that replay has been blocked because the local
	// and remote tag lineages forked. This is a terminal state until an
	// operator explicitly selects a winner.
	StateSplitBrain State = "SPLIT_BRAIN"
	// StateRollingBack and StateResyncing are transient states used while
	// healing a split. They are visible to observers but no writes or
	// replications are accepted in these states.
	StateRollingBack State = "ROLLING_BACK"
	StateResyncing   State = "RESYNCING"
)

const (
	// SplitBrain is the exact state string used by external control planes.
	SplitBrain = StateSplitBrain
)

// GenesisOrigin identifies the shared initial tag created by NewReplica.
// Both members of a new mirror pair start with this same root tag so their
// lineages have a common ancestor even before the first replication.
const GenesisOrigin = "@genesis"

// GenesisTagTID is the TID of the shared initial tag.
const GenesisTagTID uint64 = 1

// TagKey is the identity of a tag. Two sites can independently allocate the
// same numeric TID after a partition, so a tag identity includes its origin
// site as well as the monotonic TID.
type TagKey struct {
	SiteID string `json:"site_id"`
	TID    uint64 `json:"tag_tid"`
}

// IsZero reports whether k is the zero (root predecessor) key.
func (k TagKey) IsZero() bool { return k.SiteID == "" && k.TID == 0 }

func (k TagKey) String() string {
	if k.IsZero() {
		return "0"
	}
	return fmt.Sprintf("%s/%d", k.SiteID, k.TID)
}

// EntryKey is the identity of a journal entry.
type EntryKey struct {
	SiteID string `json:"site_id"`
	TID    uint64 `json:"entry_tid"`
}

// IsZero reports whether k is the zero key.
func (k EntryKey) IsZero() bool { return k.SiteID == "" && k.TID == 0 }

func (k EntryKey) String() string {
	if k.IsZero() {
		return "0"
	}
	return fmt.Sprintf("%s/%d", k.SiteID, k.TID)
}

// Tag describes one tag in the ancestor chain.
//
// TIDs are monotonic within one branch. OriginSite makes tag identity
// unambiguous when two disconnected sites allocate the same numeric TID.
// PredecessorTagTID and PredecessorEntryTID are the lineage fields exposed by
// RBD-style mirroring. The additional *_site_id fields preserve the precise
// identity of those numeric references across a partition.
type Tag struct {
	TID                    uint64    `json:"tag_tid"`
	OriginSite             string    `json:"origin_site"`
	PredecessorTagTID      uint64    `json:"predecessor_tag_tid"`
	PredecessorEntryTID    uint64    `json:"predecessor_entry_tid"`
	PredecessorTagSiteID   string    `json:"predecessor_tag_site_id,omitempty"`
	PredecessorEntrySiteID string    `json:"predecessor_entry_site_id,omitempty"`
	FirstEntryTID          uint64    `json:"first_entry_tid,omitempty"`
	FirstEntrySiteID       string    `json:"first_entry_site_id,omitempty"`
	LastEntryTID           uint64    `json:"last_entry_tid,omitempty"`
	LastEntrySiteID        string    `json:"last_entry_site_id,omitempty"`
	EndEntryTID            uint64    `json:"end_entry_tid,omitempty"`
	EndEntrySiteID         string    `json:"end_entry_site_id,omitempty"`
	Closed                 bool      `json:"closed"`
	CreatedAt              time.Time `json:"created_at,omitempty"`
	ClosedAt               time.Time `json:"closed_at,omitempty"`
}

// Key returns the identity of the tag.
func (t Tag) Key() TagKey { return TagKey{SiteID: t.OriginSite, TID: t.TID} }

// PredecessorTagKey returns the identity of the predecessor tag. When the
// site-qualified field is omitted (for example when a caller constructs a tag
// manually), the origin of this tag is used as the predecessor origin.
func (t Tag) PredecessorTagKey() TagKey {
	if t.PredecessorTagTID == 0 {
		return TagKey{}
	}
	site := t.PredecessorTagSiteID
	if site == "" {
		site = t.OriginSite
	}
	return TagKey{SiteID: site, TID: t.PredecessorTagTID}
}

// PredecessorEntryKey returns the site-qualified predecessor entry key.
func (t Tag) PredecessorEntryKey() EntryKey {
	if t.PredecessorEntryTID == 0 {
		return EntryKey{}
	}
	site := t.PredecessorEntrySiteID
	if site == "" {
		site = t.OriginSite
	}
	return EntryKey{SiteID: site, TID: t.PredecessorEntryTID}
}

// EffectiveEnd returns the entry boundary known for the tag. A closed tag
// uses EndEntryTID; an open tag uses LastEntryTID so a fork can still be
// detected before the losing site has closed its branch.
func (t Tag) EffectiveEnd() (uint64, string) {
	if t.Closed && t.EndEntryTID != 0 {
		site := t.EndEntrySiteID
		if site == "" {
			site = t.OriginSite
		}
		return t.EndEntryTID, site
	}
	site := t.LastEntrySiteID
	if site == "" {
		site = t.OriginSite
	}
	return t.LastEntryTID, site
}

// BlockWrite is one write in a journal entry. A journal entry can contain
// several block writes, which models striped multi-object journal events.
type BlockWrite struct {
	ObjectID ObjectID `json:"object_id"`
	Offset   uint64   `json:"offset"`
	Data     []byte   `json:"data"`
}

// ObjectID identifies a block object in the replicated object set.
type ObjectID string

func (o ObjectID) String() string { return string(o) }

// JournalEntry is one ordered, atomic journal event. Writes are applied in
// slice order to one or more objects. Shard identifies the journal shard that
// owns the event; it does not change global entry TID ordering.
type JournalEntry struct {
	TID        uint64       `json:"entry_tid"`
	OriginSite string       `json:"origin_site"`
	TagTID     uint64       `json:"tag_tid"`
	TagSiteID  string       `json:"tag_site_id,omitempty"`
	Shard      uint32       `json:"shard,omitempty"`
	ClientID   string       `json:"client_id,omitempty"`
	Writes     []BlockWrite `json:"writes"`
	CreatedAt  time.Time    `json:"created_at,omitempty"`
}

// Key returns the site-qualified entry identity.
func (e JournalEntry) Key() EntryKey {
	return EntryKey{SiteID: e.OriginSite, TID: e.TID}
}

// TagKey returns the site-qualified tag identity.
func (e JournalEntry) TagKey() TagKey {
	site := e.TagSiteID
	if site == "" {
		site = GenesisOrigin
	}
	return TagKey{SiteID: site, TID: e.TagTID}
}

// Clone returns a deep copy, including write payloads.
func (e JournalEntry) Clone() JournalEntry {
	out := e
	out.Writes = cloneWrites(e.Writes)
	return out
}

// CommitPosition is a client's durable journal cursor.
type CommitPosition struct {
	ClientID    string    `json:"client_id"`
	EntryTID    uint64    `json:"entry_tid"`
	EntrySiteID string    `json:"entry_site_id,omitempty"`
	TagTID      uint64    `json:"tag_tid,omitempty"`
	TagSiteID   string    `json:"tag_site_id,omitempty"`
	UpdatedAt   time.Time `json:"updated_at,omitempty"`
}

// CommitCursor is an alias retained for callers that use the RBD terminology.
type CommitCursor = CommitPosition

// Snapshot is a point-in-time, copy-safe view used by a secondary to replay a
// source. It intentionally contains no mutable pointers.
type Snapshot struct {
	SiteID       string           `json:"site_id"`
	Role         Role             `json:"role"`
	State        State            `json:"state"`
	Tip          TagKey           `json:"tip"`
	Tags         []Tag            `json:"tags"`
	Entries      []JournalEntry   `json:"entries"`
	Commits      []CommitPosition `json:"commits,omitempty"`
	SplitBrain   *Fork            `json:"split_brain,omitempty"`
	ReplayCursor uint64           `json:"replay_cursor,omitempty"`
}

// ReplicationResult describes one incremental replay attempt.
type ReplicationResult struct {
	SourceSite     string `json:"source_site"`
	TagsApplied    int    `json:"tags_applied"`
	EntriesApplied int    `json:"entries_applied"`
	EntriesKept    int    `json:"entries_kept"`
	LastEntryTID   uint64 `json:"last_entry_tid,omitempty"`
	SplitBrain     *Fork  `json:"split_brain,omitempty"`
}

// SyncResult is an alias for ReplicationResult.
type SyncResult = ReplicationResult

// Fork contains the precise lineage comparison that caused replay to be
// blocked. ForkEntryTID is the last entry that both branches shared. The
// winner branch may contain entries after this boundary; the losing branch
// must discard all of its entries after it.
type Fork struct {
	DetectedAt         time.Time `json:"detected_at"`
	LocalSite          string    `json:"local_site"`
	RemoteSite         string    `json:"remote_site"`
	LocalTip           TagKey    `json:"local_tip"`
	RemoteTip          TagKey    `json:"remote_tip"`
	CommonTag          *Tag      `json:"common_tag,omitempty"`
	CommonTagKey       TagKey    `json:"common_tag_key"`
	LocalBranchTag     TagKey    `json:"local_branch_tag,omitempty"`
	RemoteBranchTag    TagKey    `json:"remote_branch_tag,omitempty"`
	ForkEntryTID       uint64    `json:"fork_entry_tid"`
	ForkEntrySiteID    string    `json:"fork_entry_site_id,omitempty"`
	LocalForkEntryTID  uint64    `json:"local_fork_entry_tid,omitempty"`
	RemoteForkEntryTID uint64    `json:"remote_fork_entry_tid,omitempty"`
	Reason             string    `json:"reason"`
}

// BlockDelta is one differing block extent to synchronize. Length is derived
// from Data. Delete removes an extent the winner does not have.
type BlockDelta struct {
	ObjectID ObjectID `json:"object_id"`
	Offset   uint64   `json:"offset"`
	Data     []byte   `json:"data,omitempty"`
	Delete   bool     `json:"delete,omitempty"`
}

// ResolutionResult reports an operator-selected split-brain recovery.
type ResolutionResult struct {
	WinnerSite        string       `json:"winner_site"`
	LoserSite         string       `json:"loser_site"`
	Fork              *Fork        `json:"fork,omitempty"`
	RolledBackEntries int          `json:"rolled_back_entries"`
	RolledBackTags    int          `json:"rolled_back_tags"`
	ReplayedEntries   int          `json:"replayed_entries"`
	ResyncedBlocks    int          `json:"resynced_blocks"`
	Deltas            []BlockDelta `json:"deltas,omitempty"`
}

// SwitchoverResult describes a planned, lossless role switch.
type SwitchoverResult struct {
	ClosedTag        Tag    `json:"closed_tag"`
	CaughtUpEntryTID uint64 `json:"caught_up_entry_tid"`
	NewTag           Tag    `json:"new_tag"`
	NewPrimary       string `json:"new_primary"`
	OldPrimary       string `json:"old_primary"`
}

func cloneTags(in []Tag) []Tag {
	if in == nil {
		return nil
	}
	out := make([]Tag, len(in))
	copy(out, in)
	return out
}

func cloneEntries(in []JournalEntry) []JournalEntry {
	if in == nil {
		return nil
	}
	out := make([]JournalEntry, len(in))
	for i := range in {
		out[i] = in[i].Clone()
	}
	return out
}

func cloneWrites(in []BlockWrite) []BlockWrite {
	if in == nil {
		return nil
	}
	out := make([]BlockWrite, len(in))
	for i := range in {
		out[i] = in[i]
		if in[i].Data != nil {
			out[i].Data = append([]byte(nil), in[i].Data...)
		}
	}
	return out
}

func cloneDeltas(in []BlockDelta) []BlockDelta {
	if in == nil {
		return nil
	}
	out := make([]BlockDelta, len(in))
	for i := range in {
		out[i] = in[i]
		if in[i].Data != nil {
			out[i].Data = append([]byte(nil), in[i].Data...)
		}
	}
	return out
}

func sameWrites(a, b []BlockWrite) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i].ObjectID != b[i].ObjectID || a[i].Offset != b[i].Offset {
			return false
		}
		if !bytes.Equal(a[i].Data, b[i].Data) {
			return false
		}
	}
	return true
}
