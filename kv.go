package mvkv

import "sort"

// RangeResponse is the result of a key or prefix read.
type RangeResponse struct {
	// Kvs holds the matching live keys, ordered by key.
	Kvs []*KeyValue
	// Count is len(Kvs).
	Count int64
	// Revision is the engine revision at which the read executed.
	Revision int64
}

// PutResponse is the result of a Put.
type PutResponse struct {
	// Revision is the revision at which the put was applied.
	Revision int64
	// PrevKv is the previous key state, or nil if the key was newly created.
	PrevKv *KeyValue
}

// DeleteResponse is the result of a Delete.
type DeleteResponse struct {
	// Revision is the revision at which the delete was applied.
	Revision int64
	// Deleted is the number of keys removed.
	Deleted int64
	// PrevKvs holds copies of every removed key, ordered by key.
	PrevKvs []*KeyValue
}

// Range returns the live key stored at key, or nil when it does not exist.
func (e *Engine) Range(key []byte) *RangeResponse {
	e.mu.RLock()
	defer e.mu.RUnlock()
	resp := &RangeResponse{Revision: e.rev}
	if kv, ok := e.kv[string(key)]; ok {
		resp.Kvs = []*KeyValue{kv.clone()}
		resp.Count = 1
	}
	return resp
}

// RangePrefix returns every live key having prefix, ordered by key.
func (e *Engine) RangePrefix(prefix []byte) *RangeResponse {
	e.mu.RLock()
	defer e.mu.RUnlock()
	resp := &RangeResponse{Revision: e.rev, Kvs: rangePrefixLocked(e, prefix)}
	resp.Count = int64(len(resp.Kvs))
	return resp
}

// rangePrefixLocked returns sorted, cloned matches. Caller holds e.mu (read or
// write).
func rangePrefixLocked(e *Engine, prefix []byte) []*KeyValue {
	p := string(prefix)
	out := make([]*KeyValue, 0)
	for k, kv := range e.kv {
		if hasPrefix(k, p) {
			out = append(out, kv.clone())
		}
	}
	sort.Slice(out, func(i, j int) bool { return string(out[i].Key) < string(out[j].Key) })
	return out
}

func hasPrefix(s, prefix string) bool {
	return len(s) >= len(prefix) && s[:len(prefix)] == prefix
}

// Put stores value under key. leaseID must reference an existing lease or be 0
// for an unbound key. Attaching a key to a lease detaches it from any previous
// lease. Every successful Put consumes one new revision.
func (e *Engine) Put(key, value []byte, leaseID int64) (*PutResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.putLocked(key, value, leaseID)
}

// putLocked applies a Put. Caller must hold e.mu in write mode.
func (e *Engine) putLocked(key, value []byte, leaseID int64) (*PutResponse, error) {
	if leaseID != 0 {
		if _, ok := e.leases[leaseID]; !ok {
			return nil, ErrLeaseNotFound
		}
	}
	ks := string(key)
	rev := e.advance()

	var prev *KeyValue
	if old, ok := e.kv[ks]; ok {
		prev = old.clone()
		if old.Lease != 0 && old.Lease != leaseID {
			e.detachLocked(old.Lease, ks)
		}
	}

	kv := &KeyValue{
		Key:            append([]byte(nil), key...),
		Value:          append([]byte(nil), value...),
		CreateRevision: rev,
		ModRevision:    rev,
		Version:        1,
		Lease:          leaseID,
	}
	if prev != nil {
		kv.CreateRevision = prev.CreateRevision
		kv.Version = prev.Version + 1
	}
	e.kv[ks] = kv

	if leaseID != 0 {
		set := e.leaseKeys[leaseID]
		if set == nil {
			set = make(map[string]struct{})
			e.leaseKeys[leaseID] = set
		}
		set[ks] = struct{}{}
	}

	ev := &Event{Type: EventPut, Kv: kv.clone(), PrevKv: prev}
	e.history[rev] = append(e.history[rev], ev)
	e.dispatch(rev, e.history[rev])
	return &PutResponse{Revision: rev, PrevKv: prev}, nil
}

// Delete removes the key stored at key. Deleting a missing key still consumes
// no key (no state change) does not consume a new revision, matching etcd
// semantics: revisions advance only on actual changes.
func (e *Engine) Delete(key []byte) (*DeleteResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.deleteLocked(key, false)
}

// DeletePrefix removes every live key having prefix in one revision.
func (e *Engine) DeletePrefix(prefix []byte) (*DeleteResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	return e.deleteLocked(prefix, true)
}

// deleteLocked applies a single-key (isPrefix == false) or prefix delete.
// Caller must hold e.mu in write mode.
func (e *Engine) deleteLocked(target []byte, isPrefix bool) (*DeleteResponse, error) {
	resp := &DeleteResponse{Revision: e.rev}

	var victims []string
	if isPrefix {
		p := string(target)
		for k := range e.kv {
			if hasPrefix(k, p) {
				victims = append(victims, k)
			}
		}
	} else if _, ok := e.kv[string(target)]; ok {
		victims = append(victims, string(target))
	}
	sort.Strings(victims)
	if len(victims) == 0 {
		return resp, nil
	}

	rev := e.advance()
	resp.Revision = rev

	for _, ks := range victims {
		old := e.kv[ks]
		prev := old.clone()
		if old.Lease != 0 {
			e.detachLocked(old.Lease, ks)
		}
		delete(e.kv, ks)

		dead := old.clone()
		dead.ModRevision = rev
		ev := &Event{Type: EventDelete, Kv: dead, PrevKv: prev}
		e.history[rev] = append(e.history[rev], ev)
		resp.Deleted++
		resp.PrevKvs = append(resp.PrevKvs, prev)
	}
	if len(victims) > 0 {
		e.dispatch(rev, e.history[rev])
	}
	return resp, nil
}

// detachLocked removes key from a lease's attachment set. Caller must hold
// e.mu in write mode.
func (e *Engine) detachLocked(leaseID int64, key string) {
	if set, ok := e.leaseKeys[leaseID]; ok {
		delete(set, key)
		if len(set) == 0 {
			delete(e.leaseKeys, leaseID)
		}
	}
}
