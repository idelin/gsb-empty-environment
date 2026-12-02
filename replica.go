package mirror

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// Replica is an in-memory mirrored block image. It stores the full journal,
// tag ancestry, block extents, client commit cursors, and role/state needed
// by a disaster-recovery control plane.
type Replica struct {
	mu sync.RWMutex

	siteID string
	role   Role
	state  State

	tags     map[TagKey]Tag
	lineage  []TagKey
	writeTag TagKey

	entries  []JournalEntry
	entryIdx map[EntryKey]int
	objects  *objectStore
	commits  map[string]CommitPosition

	nextTagTID   uint64
	nextEntryTID uint64
	split        *Fork
}

// NewReplica creates a replica with the shared genesis tag. Both sides of a
// new mirror pair receive the same genesis identity, which gives lineage
// comparison a valid common root before the first replication.
func NewReplica(siteID string, role Role) (*Replica, error) {
	if siteID == "" {
		return nil, fmt.Errorf("mirror: empty site id")
	}
	if role != RolePrimary && role != RoleSecondary {
		return nil, ErrInvalidRole
	}
	now := time.Now().UTC()
	genesis := Tag{
		TID:        GenesisTagTID,
		OriginSite: GenesisOrigin,
		CreatedAt:  now,
	}
	r := &Replica{
		siteID:       siteID,
		role:         role,
		state:        StateActive,
		tags:         map[TagKey]Tag{genesis.Key(): genesis},
		lineage:      []TagKey{genesis.Key()},
		entries:      nil,
		entryIdx:     make(map[EntryKey]int),
		objects:      newObjectStore(),
		commits:      make(map[string]CommitPosition),
		nextTagTID:   GenesisTagTID + 1,
		nextEntryTID: 1,
	}
	if role == RolePrimary {
		r.writeTag = genesis.Key()
	}
	return r, nil
}

// New is a concise alias for NewReplica.
func New(siteID string, role Role) (*Replica, error) { return NewReplica(siteID, role) }

// MustNewReplica is a panic-on-error convenience constructor for tests and
// control-plane initialization paths.
func MustNewReplica(siteID string, role Role) *Replica {
	r, err := NewReplica(siteID, role)
	if err != nil {
		panic(err)
	}
	return r
}

// SiteID returns the immutable site identity.
func (r *Replica) SiteID() string {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.siteID
}

// Role returns the current role.
func (r *Replica) Role() Role {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.role
}

// State returns the current operational state.
func (r *Replica) State() State {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.state
}

// HasSplitBrain reports whether replay is blocked by a detected fork.
func (r *Replica) HasSplitBrain() bool {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.state == StateSplitBrain
}

// ReplayBlocked is an alias for HasSplitBrain.
func (r *Replica) ReplayBlocked() bool { return r.HasSplitBrain() }

// SplitBrain returns a copy of the recorded fork, if replay is blocked.
func (r *Replica) SplitBrain() *Fork {
	r.mu.RLock()
	defer r.mu.RUnlock()
	if r.split == nil {
		return nil
	}
	f := *r.split
	return &f
}

// Tags returns the canonical tag ancestor chain in root-to-tip order.
func (r *Replica) Tags() []Tag {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([]Tag, 0, len(r.lineage))
	for _, key := range r.lineage {
		if tag, ok := r.tags[key]; ok {
			out = append(out, tag)
		}
	}
	return out
}

// Tip returns the current tag at the end of the local lineage.
func (r *Replica) Tip() (Tag, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.tipLocked()
}

// CurrentTag is an alias for Tip.
func (r *Replica) CurrentTag() (Tag, bool) { return r.Tip() }

// WriteTag returns the tag currently receiving primary writes, if any.
func (r *Replica) WriteTag() (Tag, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	tag, ok := r.tags[r.writeTag]
	return tag, ok
}

// TagByKey returns a tag by its site-qualified identity.
func (r *Replica) TagByKey(key TagKey) (Tag, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	t, ok := r.tags[key]
	return t, ok
}

// Tag returns the first tag in the lineage with the requested numeric TID.
// Numeric TIDs can collide across partitioned sites; use TagByKey when the
// identity is known.
func (r *Replica) Tag(tid uint64) (Tag, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	for _, key := range r.lineage {
		if key.TID == tid {
			return r.tags[key], true
		}
	}
	return Tag{}, false
}

// Entries returns a deep copy of the local journal in replay order.
func (r *Replica) Entries() []JournalEntry {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return cloneEntries(r.entries)
}

// LastEntry returns the last journal entry in replay order.
func (r *Replica) LastEntry() (JournalEntry, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	if len(r.entries) == 0 {
		return JournalEntry{}, false
	}
	return r.entries[len(r.entries)-1].Clone(), true
}

// ShardEntries returns the entries assigned to one journal shard.
func (r *Replica) ShardEntries(shard uint32) []JournalEntry {
	r.mu.RLock()
	defer r.mu.RUnlock()
	var out []JournalEntry
	for _, e := range r.entries {
		if e.Shard == shard {
			out = append(out, e.Clone())
		}
	}
	return out
}

// Objects returns all object IDs currently present in the block store.
func (r *Replica) Objects() []ObjectID {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.objects.allObjectIDs()
}

// ObjectData returns a copy of the exact-offset extents for one object.
func (r *Replica) ObjectData(id ObjectID) map[uint64][]byte {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.objects.objectSnapshot(id)
}

// ObjectSize returns the largest end offset of any extent in the object.
func (r *Replica) ObjectSize(id ObjectID) uint64 {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.objects.size(id)
}

// Read returns the bytes visible in [offset, offset+length). Extents that
// begin at a larger offset overlay smaller extents if they overlap.
func (r *Replica) Read(id ObjectID, offset, length uint64) []byte {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.objects.read(id, offset, length)
}

// CommitPosition returns the durable cursor for a client.
func (r *Replica) CommitPosition(clientID string) (uint64, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	pos, ok := r.commits[clientID]
	if !ok {
		return 0, false
	}
	return pos.EntryTID, true
}

// CommitCursors returns all client commit cursors, sorted by client ID.
func (r *Replica) CommitCursors() []CommitPosition {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([]CommitPosition, 0, len(r.commits))
	for _, c := range r.commits {
		out = append(out, c)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ClientID < out[j].ClientID })
	return out
}

// Commit advances a client cursor to an existing local entry. It is
// monotonic; moving backwards is rejected.
func (r *Replica) Commit(clientID string, entryTID uint64) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.state == StateSplitBrain || r.state == StateRollingBack || r.state == StateResyncing {
		return splitOrBusyError(r)
	}
	if clientID == "" {
		return fmt.Errorf("mirror: empty client id")
	}
	if entryTID == 0 {
		return ErrStaleCommit
	}
	var found *JournalEntry
	for i := range r.entries {
		if r.entries[i].TID == entryTID {
			found = &r.entries[i]
			break
		}
	}
	if found == nil {
		return fmt.Errorf("%w: entry %d is not present", ErrStaleCommit, entryTID)
	}
	prev, ok := r.commits[clientID]
	if ok && entryTID < prev.EntryTID {
		return fmt.Errorf("%w: cursor %d -> %d", ErrStaleCommit, prev.EntryTID, entryTID)
	}
	pos := CommitPosition{
		ClientID:    clientID,
		EntryTID:    entryTID,
		EntrySiteID: found.OriginSite,
		TagTID:      found.TagTID,
		TagSiteID:   found.TagKey().SiteID,
		UpdatedAt:   time.Now().UTC(),
	}
	r.commits[clientID] = pos
	return nil
}

// CommitTo is an alias for Commit.
func (r *Replica) CommitTo(clientID string, entryTID uint64) error {
	return r.Commit(clientID, entryTID)
}

// CommitEntry advances a client cursor to a site-qualified entry identity.
func (r *Replica) CommitEntry(clientID string, key EntryKey) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.state == StateSplitBrain || r.state == StateRollingBack || r.state == StateResyncing {
		return splitOrBusyError(r)
	}
	if clientID == "" || key.IsZero() {
		return ErrStaleCommit
	}
	idx, ok := r.entryIdx[key]
	if !ok {
		return fmt.Errorf("%w: entry %s is not present", ErrStaleCommit, key)
	}
	entry := r.entries[idx]
	prev, hasPrev := r.commits[clientID]
	if hasPrev && key.TID < prev.EntryTID {
		return fmt.Errorf("%w: cursor %d -> %d", ErrStaleCommit, prev.EntryTID, key.TID)
	}
	r.commits[clientID] = CommitPosition{
		ClientID:    clientID,
		EntryTID:    key.TID,
		EntrySiteID: key.SiteID,
		TagTID:      entry.TagTID,
		TagSiteID:   entry.TagKey().SiteID,
		UpdatedAt:   time.Now().UTC(),
	}
	return nil
}

// Append writes one striped journal entry to shard zero.
func (r *Replica) Append(clientID string, writes ...BlockWrite) (JournalEntry, error) {
	return r.AppendToShard(clientID, 0, writes...)
}

// AppendWrites is a slice-based alias for Append.
func (r *Replica) AppendWrites(clientID string, writes []BlockWrite) (JournalEntry, error) {
	return r.AppendToShard(clientID, 0, writes...)
}

// AppendStriped appends one atomic multi-object event to a specified
// journal shard.
func (r *Replica) AppendStriped(clientID string, shard uint32, writes ...BlockWrite) (JournalEntry, error) {
	return r.AppendToShard(clientID, shard, writes...)
}

// AppendToShard appends one atomic multi-object event to a journal shard.
// Entry TID ordering remains global; Shard is a placement hint.
func (r *Replica) AppendToShard(clientID string, shard uint32, writes ...BlockWrite) (JournalEntry, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.role != RolePrimary {
		return JournalEntry{}, ErrNotPrimary
	}
	if err := r.writableLocked(); err != nil {
		return JournalEntry{}, err
	}
	tag, ok := r.tags[r.writeTag]
	if !ok {
		return JournalEntry{}, ErrNoOpenTag
	}
	if tag.Closed {
		return JournalEntry{}, ErrTagClosed
	}

	tid := r.nextEntryTID
	if tid == 0 {
		tid = 1
	}
	now := time.Now().UTC()
	entry := JournalEntry{
		TID:        tid,
		OriginSite: r.siteID,
		TagTID:     tag.TID,
		TagSiteID:  tag.OriginSite,
		Shard:      shard,
		ClientID:   clientID,
		Writes:     cloneWrites(writes),
		CreatedAt:  now,
	}
	r.appendEntryLocked(entry, true)
	r.nextEntryTID = tid + 1

	if tag.FirstEntryTID == 0 || tid < tag.FirstEntryTID {
		tag.FirstEntryTID = tid
		tag.FirstEntrySiteID = r.siteID
	}
	tag.LastEntryTID = tid
	tag.LastEntrySiteID = r.siteID
	r.tags[tag.Key()] = tag
	return entry.Clone(), nil
}

// CloseTag closes the active primary tag at its last locally visible entry.
// Closing is the first half of a planned switchover.
func (r *Replica) CloseTag() (Tag, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.role != RolePrimary {
		return Tag{}, ErrNotPrimary
	}
	if err := r.writableLocked(); err != nil {
		return Tag{}, err
	}
	tag, ok := r.tags[r.writeTag]
	if !ok {
		return Tag{}, ErrNoOpenTag
	}
	if tag.Closed {
		return Tag{}, ErrTagClosed
	}
	closed := r.closeTagLocked(tag)
	return closed, nil
}

// CloseCurrentTag is an alias for CloseTag.
func (r *Replica) CloseCurrentTag() (Tag, error) { return r.CloseTag() }

// OpenTag opens a new child of the current closed tip and makes it the
// primary write tag. It is useful for segmenting a continuous primary.
func (r *Replica) OpenTag() (Tag, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.role != RolePrimary {
		return Tag{}, ErrNotPrimary
	}
	if err := r.writableLocked(); err != nil {
		return Tag{}, err
	}
	tip, ok := r.tipLocked()
	if !ok {
		return Tag{}, ErrTagChain
	}
	if !tip.Closed {
		return Tag{}, fmt.Errorf("%w: current tag is still open", ErrTagChain)
	}
	child := r.newChildTagLocked(tip)
	r.writeTag = child.Key()
	return child, nil
}

// Demote cleanly closes the active tag and moves the replica to the
// secondary role. The tag remains available as a replication source.
func (r *Replica) Demote() (Tag, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.role != RolePrimary {
		return Tag{}, ErrNotPrimary
	}
	if err := r.writableLocked(); err != nil {
		return Tag{}, err
	}
	var closed Tag
	tag, ok := r.tags[r.writeTag]
	if !ok {
		return Tag{}, ErrNoOpenTag
	}
	if tag.Closed {
		closed = tag
	} else {
		closed = r.closeTagLocked(tag)
	}
	r.role = RoleSecondary
	r.state = StateDemoted
	r.writeTag = TagKey{}
	return closed, nil
}

// Promote safely promotes a secondary. The current tip must be closed and
// every entry through predecessor_entry_tid must already have been replayed.
// Only after those checks does it open the next tag and permit writes.
func (r *Replica) Promote() (Tag, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.role != RoleSecondary {
		return Tag{}, ErrNotSecondary
	}
	if err := r.promotableLocked(true); err != nil {
		return Tag{}, err
	}
	tip, _ := r.tipLocked()
	child := r.newChildTagLocked(tip)
	r.role = RolePrimary
	r.state = StateActive
	r.writeTag = child.Key()
	return child, nil
}

// ForcePromote promotes a secondary without waiting for the old primary's
// close. It closes the locally visible tip at the local replay boundary and
// creates a sibling branch. If the old primary continued writing, reconnect
// will detect the fork and block replay until arbitration.
func (r *Replica) ForcePromote() (Tag, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.role != RoleSecondary {
		return Tag{}, ErrNotSecondary
	}
	if r.state == StateSplitBrain || r.state == StateRollingBack || r.state == StateResyncing {
		return Tag{}, splitOrBusyError(r)
	}
	if r.state != StateActive && r.state != StateDemoted {
		return Tag{}, ErrInvalidState
	}
	tip, ok := r.tipLocked()
	if !ok {
		return Tag{}, ErrTagChain
	}
	if !tip.Closed {
		tip = r.closeTagLocked(tip)
	}
	// A force promotion is deliberately allowed when the local tip is not
	// caught up with the old primary. That is exactly how a split branch is
	// born; safety is restored by blocking replay on reconnect.
	child := r.newChildTagLocked(tip)
	r.role = RolePrimary
	r.state = StateActive
	r.writeTag = child.Key()
	return child, nil
}

// Snapshot returns a copy-safe view for incremental replay.
func (r *Replica) Snapshot() Snapshot {
	r.mu.RLock()
	defer r.mu.RUnlock()
	tip, _ := r.tipLocked()
	var cursor uint64
	if n := len(r.entries); n > 0 {
		for i := n - 1; i >= 0; i-- {
			if r.entries[i].TID > cursor {
				cursor = r.entries[i].TID
			}
		}
	}
	commits := make([]CommitPosition, 0, len(r.commits))
	for _, c := range r.commits {
		commits = append(commits, c)
	}
	sort.Slice(commits, func(i, j int) bool {
		if commits[i].ClientID == commits[j].ClientID {
			return commits[i].EntryTID < commits[j].EntryTID
		}
		return commits[i].ClientID < commits[j].ClientID
	})
	var fork *Fork
	if r.split != nil {
		f := *r.split
		fork = &f
	}
	return Snapshot{
		SiteID:       r.siteID,
		Role:         r.role,
		State:        r.state,
		Tip:          tip.Key(),
		Tags:         r.tagsLocked(),
		Entries:      cloneEntries(r.entries),
		Commits:      commits,
		SplitBrain:   fork,
		ReplayCursor: cursor,
	}
}

func (r *Replica) writableLocked() error {
	switch r.state {
	case StateActive:
		return nil
	case StateSplitBrain:
		if r.split != nil {
			return splitErr(r.split)
		}
		return ErrSplitBrain
	default:
		return fmt.Errorf("%w: %s", ErrInvalidState, r.state)
	}
}

func (r *Replica) promotableLocked(requireCaughtUp bool) error {
	switch r.state {
	case StateActive, StateDemoted:
	default:
		if r.state == StateSplitBrain {
			if r.split != nil {
				return splitErr(r.split)
			}
			return ErrSplitBrain
		}
		return fmt.Errorf("%w: %s", ErrInvalidState, r.state)
	}
	tip, ok := r.tipLocked()
	if !ok {
		return ErrTagChain
	}
	if !tip.Closed {
		return fmt.Errorf("%w: tag %s is still open", ErrNotCaughtUp, tip.Key())
	}
	if !requireCaughtUp {
		return nil
	}
	endTID, endSite := tip.EffectiveEnd()
	if endTID == 0 {
		return nil
	}
	key := EntryKey{SiteID: endSite, TID: endTID}
	if _, ok := r.entryIdx[key]; !ok {
		return fmt.Errorf("%w: missing entry %s", ErrNotCaughtUp, key)
	}
	return nil
}

func (r *Replica) tipLocked() (Tag, bool) {
	if len(r.lineage) == 0 {
		return Tag{}, false
	}
	tag, ok := r.tags[r.lineage[len(r.lineage)-1]]
	return tag, ok
}

func (r *Replica) tagsLocked() []Tag {
	out := make([]Tag, 0, len(r.lineage))
	for _, key := range r.lineage {
		if tag, ok := r.tags[key]; ok {
			out = append(out, tag)
		}
	}
	return out
}

func (r *Replica) closeTagLocked(tag Tag) Tag {
	now := time.Now().UTC()
	if tag.LastEntryTID != 0 {
		tag.EndEntryTID = tag.LastEntryTID
		tag.EndEntrySiteID = tag.LastEntrySiteID
	} else {
		pred := tag.PredecessorEntryKey()
		tag.EndEntryTID = pred.TID
		tag.EndEntrySiteID = pred.SiteID
	}
	tag.Closed = true
	tag.ClosedAt = now
	if tag.CreatedAt.IsZero() {
		tag.CreatedAt = now
	}
	r.tags[tag.Key()] = tag
	return tag
}

func (r *Replica) newChildTagLocked(parent Tag) Tag {
	tid := r.nextTagTID
	if tid <= parent.TID {
		tid = parent.TID + 1
	}
	// Both sites may allocate the same numeric TID after a partition. The
	// origin site keeps the identity unambiguous.
	child := Tag{
		TID:                    tid,
		OriginSite:             r.siteID,
		PredecessorTagTID:      parent.TID,
		PredecessorTagSiteID:   parent.OriginSite,
		PredecessorEntryTID:    parent.EndEntryTID,
		PredecessorEntrySiteID: parent.EndEntrySiteID,
		CreatedAt:              time.Now().UTC(),
	}
	r.tags[child.Key()] = child
	r.lineage = append(r.lineage, child.Key())
	r.nextTagTID = tid + 1
	return child
}

func (r *Replica) appendEntryLocked(entry JournalEntry, apply bool) {
	r.entries = append(r.entries, entry.Clone())
	r.entryIdx[entry.Key()] = len(r.entries) - 1
	if apply {
		r.objects.apply(entry.Writes)
	}
	if entry.TID >= r.nextEntryTID {
		r.nextEntryTID = entry.TID + 1
	}
}

func (r *Replica) rebuildBlocksLocked() {
	store := newObjectStore()
	for _, entry := range r.entries {
		store.apply(entry.Writes)
	}
	r.objects = store
}

func splitOrBusyError(r *Replica) error {
	if r.state == StateSplitBrain {
		if r.split != nil {
			return splitErr(r.split)
		}
		return ErrSplitBrain
	}
	return fmt.Errorf("%w: %s", ErrInvalidState, r.state)
}
