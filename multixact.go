package pgmvcc

// MultiXactStatus describes one member's role in a MultiXact.
type MultiXactStatus uint8

const (
	// MultiXactStatusForUpdate is a delete/update by FOR UPDATE.
	MultiXactStatusForUpdate MultiXactStatus = iota
	// MultiXactStatusNoKeyUpdate is a delete/update by FOR NO KEY UPDATE.
	MultiXactStatusNoKeyUpdate
	// MultiXactStatusShare is a FOR SHARE row lock.
	MultiXactStatusShare
	// MultiXactStatusKeyShare is a FOR KEY SHARE row lock.
	MultiXactStatusKeyShare
)

const (
	MultiXactForUpdate   = MultiXactStatusForUpdate
	MultiXactNoKeyUpdate = MultiXactStatusNoKeyUpdate
	MultiXactShare       = MultiXactStatusShare
	MultiXactKeyShare    = MultiXactStatusKeyShare

	MultiXactStatusForShare = MultiXactStatusShare
)

// IsUpdate reports whether the member changes the tuple rather than merely
// locking it.
func (status MultiXactStatus) IsUpdate() bool {
	return status == MultiXactStatusForUpdate || status == MultiXactStatusNoKeyUpdate
}

// IsLockOnly reports whether the member is a row lock that does not affect
// tuple visibility.
func (status MultiXactStatus) IsLockOnly() bool {
	return status == MultiXactStatusShare || status == MultiXactStatusKeyShare
}

func (status MultiXactStatus) String() string {
	switch status {
	case MultiXactStatusForUpdate:
		return "FOR UPDATE"
	case MultiXactStatusNoKeyUpdate:
		return "FOR NO KEY UPDATE"
	case MultiXactStatusShare:
		return "FOR SHARE"
	case MultiXactStatusKeyShare:
		return "FOR KEY SHARE"
	default:
		return "UNKNOWN"
	}
}

// MultiXactMember is one transaction in a MultiXact member list.  CID is only
// meaningful when Xid is the currently executing transaction.
type MultiXactMember struct {
	Xid    TransactionId
	Status MultiXactStatus
	CID    CommandId
}

// MultiXactStore resolves a MultiXactId to its member list.
type MultiXactStore interface {
	GetMembers(mxid MultiXactId) ([]MultiXactMember, bool)
}

// MultiXactAllocator is implemented by stores that can create a new
// MultiXact.  VACUUM uses it to rewrite a member list after dropping stale
// lock members; without it, VACUUM only performs rewrites that do not need a
// fresh MultiXactId.
type MultiXactAllocator interface {
	CreateMultiXact(members []MultiXactMember) MultiXactId
}

// MultiXactMap is an immutable-by-convention in-memory MultiXact store.
type MultiXactMap map[MultiXactId][]MultiXactMember

// GetMembers implements MultiXactStore.
func (store MultiXactMap) GetMembers(mxid MultiXactId) ([]MultiXactMember, bool) {
	members, ok := store[mxid]
	if !ok {
		return nil, false
	}
	return append([]MultiXactMember(nil), members...), true
}

// MultiXactHeap is an in-memory MultiXact store with allocation support.
type MultiXactHeap struct {
	Members map[MultiXactId][]MultiXactMember
	NextID  MultiXactId
}

// NewMultiXactHeap returns an empty MultiXact store whose first allocated id
// is 1.
func NewMultiXactHeap() *MultiXactHeap {
	return &MultiXactHeap{
		Members: make(map[MultiXactId][]MultiXactMember),
		NextID:  FirstNormalMultiXactId,
	}
}

// GetMembers implements MultiXactStore.
func (store *MultiXactHeap) GetMembers(mxid MultiXactId) ([]MultiXactMember, bool) {
	if store == nil || !mxid.IsValid() {
		return nil, false
	}
	members, ok := store.Members[mxid]
	if !ok {
		return nil, false
	}
	return append([]MultiXactMember(nil), members...), true
}

// AddMultiXact records a member list under an explicit id.
func (store *MultiXactHeap) AddMultiXact(mxid MultiXactId, members []MultiXactMember) {
	if store == nil || !mxid.IsValid() {
		return
	}
	if store.Members == nil {
		store.Members = make(map[MultiXactId][]MultiXactMember)
	}
	store.Members[mxid] = append([]MultiXactMember(nil), members...)
	if !store.NextID.IsValid() || store.NextID == mxid ||
		MultiXactIdPrecedes(store.NextID, mxid) {
		store.NextID = NextMultiXactId(mxid)
	}
}

// CreateMultiXact implements MultiXactAllocator.
func (store *MultiXactHeap) CreateMultiXact(members []MultiXactMember) MultiXactId {
	if store.Members == nil {
		store.Members = make(map[MultiXactId][]MultiXactMember)
	}
	if !store.NextID.IsValid() {
		store.NextID = FirstNormalMultiXactId
	}
	for {
		mxid := store.NextID
		store.NextID = NextMultiXactId(store.NextID)
		if _, exists := store.Members[mxid]; exists {
			continue
		}
		store.Members[mxid] = append([]MultiXactMember(nil), members...)
		return mxid
	}
}
