package posixlock

import (
	"context"
	"sort"
	"sync"
)

// FileLocker is the byte-range lock state for one file or inode.
type FileLocker struct {
	mu           sync.Mutex
	owners       map[Owner][]segment
	waiters      []*waiter
	nextWaiterID uint64
}

type waiter struct {
	id        uint64
	owner     Owner
	typ       LockType
	region    span
	done      chan struct{}
	completed bool
	result    error
}

// NewFileLocker creates an empty lock space for one resource.
func NewFileLocker() *FileLocker {
	return &FileLocker{owners: make(map[Owner][]segment)}
}

// GetLK implements F_GETLK. It overwrites lk with the first conflicting lock
// and returns nil. If no lock conflicts, lk.Type is set to F_UNLCK.
func (f *FileLocker) GetLK(lk *Flock) error {
	if lk == nil {
		return ErrInvalidRequest
	}
	if lk.Type == F_UNLCK {
		return ErrInvalidRequest
	}
	region, err := lk.normalizedSpan()
	if err != nil {
		return err
	}

	f.mu.Lock()
	defer f.mu.Unlock()

	conflict, ok := f.firstConflictLocked(region, lk.Type, lk.PID)
	if !ok {
		lk.Type = F_UNLCK
		return nil
	}
	*lk = conflict.flock()
	return nil
}

// Query is a value-based wrapper around GetLK.
func (f *FileLocker) Query(lk Flock) (Flock, bool, error) {
	query := lk
	err := f.GetLK(&query)
	return query, query.Type != F_UNLCK, err
}

// SetLK implements non-blocking F_SETLK.
func (f *FileLocker) SetLK(lk Flock) error {
	region, err := lk.normalizedSpan()
	if err != nil {
		return err
	}

	f.mu.Lock()
	defer f.mu.Unlock()

	if lk.Type == F_UNLCK {
		f.unlockLocked(lk.PID, region)
		f.pumpLocked()
		return nil
	}
	if lk.Type != F_RDLCK && lk.Type != F_WRLCK {
		return ErrInvalidRequest
	}
	if _, ok := f.firstConflictLocked(region, lk.Type, lk.PID); ok {
		return ErrConflict
	}

	f.applyLocked(lk.PID, lk.Type, region)
	f.pumpLocked()
	return nil
}

// SetLKW implements blocking F_SETLKW with a Go context for cancellation.
// A context cancellation removes this request from the queue if it has not yet
// been granted.
func (f *FileLocker) SetLKW(ctx context.Context, lk Flock) error {
	if ctx == nil {
		ctx = context.Background()
	}
	if err := ctx.Err(); err != nil {
		return err
	}

	region, err := lk.normalizedSpan()
	if err != nil {
		return err
	}
	if lk.Type == F_UNLCK {
		return f.SetLK(lk)
	}
	if lk.Type != F_RDLCK && lk.Type != F_WRLCK {
		return ErrInvalidRequest
	}

	f.mu.Lock()
	if _, ok := f.firstConflictLocked(region, lk.Type, lk.PID); !ok {
		f.applyLocked(lk.PID, lk.Type, region)
		f.pumpLocked()
		f.mu.Unlock()
		return nil
	}

	if f.wouldDeadlockLocked(lk.PID, region, lk.Type) {
		f.mu.Unlock()
		return EDEADLK
	}

	f.nextWaiterID++
	waiting := &waiter{
		id:     f.nextWaiterID,
		owner:  lk.PID,
		typ:    lk.Type,
		region: region,
		done:   make(chan struct{}),
	}
	f.waiters = append(f.waiters, waiting)
	f.mu.Unlock()

	select {
	case <-waiting.done:
		return waiting.result
	case <-ctx.Done():
		f.mu.Lock()
		if waiting.completed {
			result := waiting.result
			f.mu.Unlock()
			return result
		}
		f.removeWaiterLocked(waiting.id)
		f.mu.Unlock()
		return ctx.Err()
	}
}

// Acquire is a concise wrapper for SetLKW.
func (f *FileLocker) Acquire(ctx context.Context, owner Owner, typ LockType, start, length uint64) error {
	return f.SetLKW(ctx, Flock{Type: typ, Start: start, Len: length, PID: owner})
}

// TryAcquire is a concise wrapper for non-blocking SetLK.
func (f *FileLocker) TryAcquire(owner Owner, typ LockType, start, length uint64) error {
	return f.SetLK(Flock{Type: typ, Start: start, Len: length, PID: owner})
}

// Unlock releases the owner's locks intersecting the inclusive range. Len == 0
// means an unbounded range from Start through EOF.
func (f *FileLocker) Unlock(owner Owner, start, length uint64) error {
	return f.SetLK(Flock{Type: F_UNLCK, Start: start, Len: length, PID: owner})
}

// Snapshot returns all granted intervals in deterministic order.
func (f *FileLocker) Snapshot() []LockInfo {
	f.mu.Lock()
	defer f.mu.Unlock()

	infos := make([]LockInfo, 0)
	for _, segments := range f.owners {
		for _, current := range segments {
			infos = append(infos, current.info())
		}
	}
	sort.Slice(infos, func(i, j int) bool {
		if infos[i].Start != infos[j].Start {
			return infos[i].Start < infos[j].Start
		}
		if infos[i].PID != infos[j].PID {
			return infos[i].PID < infos[j].PID
		}
		return infos[i].Type < infos[j].Type
	})
	return infos
}

// WaiterSnapshot returns queued requests in FIFO order.
func (f *FileLocker) WaiterSnapshot() []WaiterInfo {
	f.mu.Lock()
	defer f.mu.Unlock()

	result := make([]WaiterInfo, 0, len(f.waiters))
	for _, waiting := range f.waiters {
		result = append(result, WaiterInfo{
			ID:    waiting.id,
			PID:   waiting.owner,
			Type:  waiting.typ,
			Start: waiting.region.start,
			Len:   spanLength(waiting.region),
		})
	}
	return result
}

// WaiterCount returns the number of queued blocking requests.
func (f *FileLocker) WaiterCount() int {
	f.mu.Lock()
	defer f.mu.Unlock()
	return len(f.waiters)
}

func sortSegments(segments []segment) {
	sort.SliceStable(segments, func(i, j int) bool {
		if segments[i].span.start != segments[j].span.start {
			return segments[i].span.start < segments[j].span.start
		}
		if segments[i].span.end != segments[j].span.end {
			return segments[i].span.end < segments[j].span.end
		}
		if segments[i].owner != segments[j].owner {
			return segments[i].owner < segments[j].owner
		}
		return segments[i].typ < segments[j].typ
	})
}

func lockConflict(requested, held LockType) bool {
	return requested == F_WRLCK || held == F_WRLCK
}

func segmentLess(a, b segment) bool {
	if a.span.start != b.span.start {
		return a.span.start < b.span.start
	}
	if a.span.end != b.span.end {
		return a.span.end < b.span.end
	}
	if a.owner != b.owner {
		return a.owner < b.owner
	}
	return a.typ < b.typ
}

func (f *FileLocker) firstConflictLocked(target span, typ LockType, owner Owner) (segment, bool) {
	var best segment
	found := false

	for currentOwner, segments := range f.owners {
		if currentOwner == owner {
			continue
		}
		for _, current := range segments {
			if !current.span.overlaps(target) || !lockConflict(typ, current.typ) {
				continue
			}
			if !found || segmentLess(current, best) {
				best = current
				found = true
			}
		}
	}
	return best, found
}

func (f *FileLocker) blockerOwnersLocked(target span, typ LockType, owner Owner) map[Owner]struct{} {
	blockers := make(map[Owner]struct{})
	for currentOwner, segments := range f.owners {
		if currentOwner == owner {
			continue
		}
		for _, current := range segments {
			if current.span.overlaps(target) && lockConflict(typ, current.typ) {
				blockers[currentOwner] = struct{}{}
				break
			}
		}
	}
	return blockers
}

func (f *FileLocker) applyLocked(owner Owner, typ LockType, target span) {
	current := f.owners[owner]
	next := make([]segment, 0, len(current)+1)

	for _, existing := range current {
		if !existing.span.overlaps(target) {
			next = append(next, existing)
			continue
		}
		if existing.span.start < target.start {
			next = append(next, segment{
				owner: owner,
				typ:   existing.typ,
				span:  span{start: existing.span.start, end: target.start - 1},
			})
		}
		if existing.span.end > target.end {
			next = append(next, segment{
				owner: owner,
				typ:   existing.typ,
				span: span{
					start:     target.end + 1,
					end:       existing.span.end,
					unbounded: existing.span.unbounded,
				},
			})
		}
	}

	next = append(next, segment{owner: owner, typ: typ, span: target})
	f.owners[owner] = normalizeSegments(next)
}

func (f *FileLocker) unlockLocked(owner Owner, target span) {
	current := f.owners[owner]
	if len(current) == 0 {
		return
	}

	next := make([]segment, 0, len(current))
	for _, existing := range current {
		if !existing.span.overlaps(target) {
			next = append(next, existing)
			continue
		}
		if existing.span.start < target.start {
			next = append(next, segment{
				owner: owner,
				typ:   existing.typ,
				span:  span{start: existing.span.start, end: target.start - 1},
			})
		}
		if existing.span.end > target.end {
			next = append(next, segment{
				owner: owner,
				typ:   existing.typ,
				span: span{
					start:     target.end + 1,
					end:       existing.span.end,
					unbounded: existing.span.unbounded,
				},
			})
		}
	}

	if len(next) == 0 {
		delete(f.owners, owner)
		return
	}
	f.owners[owner] = normalizeSegments(next)
}

func (f *FileLocker) removeWaiterLocked(id uint64) bool {
	for index, waiting := range f.waiters {
		if waiting.id != id {
			continue
		}
		f.waiters = append(f.waiters[:index], f.waiters[index+1:]...)
		return true
	}
	return false
}

func (f *FileLocker) grantLocked(waiting *waiter) {
	f.applyLocked(waiting.owner, waiting.typ, waiting.region)
	waiting.completed = true
	waiting.result = nil
	close(waiting.done)
}

func (f *FileLocker) pumpLocked() {
	for {
		selected := -1
		for index, waiting := range f.waiters {
			if _, conflict := f.firstConflictLocked(waiting.region, waiting.typ, waiting.owner); !conflict {
				selected = index
				break
			}
		}
		if selected < 0 {
			return
		}

		waiting := f.waiters[selected]
		f.waiters = append(f.waiters[:selected], f.waiters[selected+1:]...)
		f.grantLocked(waiting)
	}
}

type waitForGraph map[Owner]map[Owner]struct{}

func (g waitForGraph) add(from, to Owner) {
	if from == to {
		return
	}
	if g[from] == nil {
		g[from] = make(map[Owner]struct{})
	}
	g[from][to] = struct{}{}
}

func (g waitForGraph) hasCycle() bool {
	const (
		unvisited = 0
		active    = 1
		done      = 2
	)
	color := make(map[Owner]int, len(g))

	var visit func(Owner) bool
	visit = func(node Owner) bool {
		color[node] = active
		for next := range g[node] {
			switch color[next] {
			case active:
				return true
			case unvisited:
				if visit(next) {
					return true
				}
			}
		}
		color[node] = done
		return false
	}

	for node := range g {
		if color[node] == unvisited && visit(node) {
			return true
		}
	}
	return false
}

func (f *FileLocker) wouldDeadlockLocked(newOwner Owner, target span, typ LockType) bool {
	graph := make(waitForGraph)

	for _, waiting := range f.waiters {
		for blocker := range f.blockerOwnersLocked(waiting.region, waiting.typ, waiting.owner) {
			graph.add(waiting.owner, blocker)
		}
	}
	for blocker := range f.blockerOwnersLocked(target, typ, newOwner) {
		graph.add(newOwner, blocker)
	}

	return graph.hasCycle()
}
