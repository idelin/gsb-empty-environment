package isis

import (
	"errors"
	"fmt"
	"sort"
	"sync"
)

var (
	// ErrNotLocalOrigin indicates an operation on an LSP-ID owned by another
	// system, or a local-system LSP that this synchronizer never originated.
	ErrNotLocalOrigin = errors.New("isis: LSP is not locally originated")
)

// SyncResult describes the exact work produced by one receive operation.
type SyncResult struct {
	// Accepted is true when the received LSP was installed or aged.
	Accepted bool
	// Updates are LSPs that must be flooded to the peer/interface that sent
	// the summary or conflicting PDU.
	Updates []LSP
	// Requests are SNP entries that must be requested from the peer in a PSNP.
	Requests []SNPEntry
	// SelfHealed contains fresh, higher-sequence copies of locally originated
	// LSPs that were altered or purged by another system.
	SelfHealed []LSP
}

// RequestPSNP converts a sync result's request list into a PSNP for level.
func (r SyncResult) RequestPSNP(level Level) PSNP {
	return NewPSNP(level, r.Requests)
}

type localKey struct {
	level Level
	id    LSPID
}

// Synchronizer owns the local system identity, the two independent LSDBs, and
// the original contents of locally originated LSPs.  Keeping the originals
// separate from the LSDB is what allows a tampered or purged local LSP to be
// regenerated with the correct payload and a strictly higher sequence number.
type Synchronizer struct {
	mu            sync.Mutex
	localSystemID SystemID
	l1            *LSDB
	l2            *LSDB
	local         map[localKey]LSP
}

// NewSynchronizer creates a synchronizer.  Missing level databases are created
// automatically.
func NewSynchronizer(localSystemID SystemID, l1, l2 *LSDB) *Synchronizer {
	if l1 == nil {
		l1 = NewLSDB(Level1)
	}
	if l2 == nil {
		l2 = NewLSDB(Level2)
	}
	return &Synchronizer{
		localSystemID: localSystemID,
		l1:            l1,
		l2:            l2,
		local:         make(map[localKey]LSP),
	}
}

// LocalSystemID returns the synchronizer's system identifier.
func (s *Synchronizer) LocalSystemID() SystemID {
	return s.localSystemID
}

// LSDB returns the database for level.
func (s *Synchronizer) LSDB(level Level) (*LSDB, error) {
	switch level {
	case Level1:
		return s.l1, nil
	case Level2:
		return s.l2, nil
	default:
		return nil, fmt.Errorf("%w: %d", ErrLevelMismatch, level)
	}
}

// Originate publishes or republishes a locally originated LSP.  If a copy of
// the LSP already exists, its sequence number is advanced before installation.
// A zero sequence number means "start at 1 (or current+1)".
func (s *Synchronizer) Originate(level Level, lsp LSP) (LSP, error) {
	if !level.Valid() {
		return LSP{}, fmt.Errorf("%w: %d", ErrLevelMismatch, level)
	}
	if lsp.LSPID.SystemID != s.localSystemID {
		return LSP{}, fmt.Errorf("%w: %s", ErrNotLocalOrigin, lsp.LSPID)
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	db, _ := s.LSDB(level)
	current, exists := db.Get(lsp.LSPID)

	next := lsp.SeqNum
	switch {
	case next == 0 && exists:
		var err error
		next, err = NextSequence(current.SeqNum)
		if err != nil {
			return LSP{}, err
		}
	case next == 0:
		next = 1
	case exists && next <= current.SeqNum:
		var err error
		next, err = NextSequence(current.SeqNum)
		if err != nil {
			return LSP{}, err
		}
	}

	out := lsp.Clone()
	out.SeqNum = next
	if out.RemainingLifetime == 0 {
		out.RemainingLifetime = DefaultRemainingLifetime
	}
	out.Seal()
	if _, err := db.Put(out); err != nil {
		return LSP{}, err
	}
	s.local[localKey{level: level, id: out.LSPID}] = out.Clone()
	return out.Clone(), nil
}

// PurgeLocal intentionally withdraws a locally originated LSP.  The purge
// retains the current sequence number; an unsolicited purge received for an LSP
// that is still locally owned instead triggers self-healing.
func (s *Synchronizer) PurgeLocal(level Level, id LSPID) (LSP, error) {
	if !level.Valid() {
		return LSP{}, fmt.Errorf("%w: %d", ErrLevelMismatch, level)
	}
	if id.SystemID != s.localSystemID {
		return LSP{}, fmt.Errorf("%w: %s", ErrNotLocalOrigin, id)
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	key := localKey{level: level, id: id}
	if _, ok := s.local[key]; !ok {
		return LSP{}, fmt.Errorf("%w: %s", ErrNotLocalOrigin, id)
	}
	db, _ := s.LSDB(level)
	current, ok := db.Get(id)
	if !ok {
		return LSP{}, fmt.Errorf("%w: %s", ErrInvalidLSP, id)
	}
	purge := current.Purge()
	if _, err := db.Put(purge); err != nil {
		return LSP{}, err
	}
	delete(s.local, key)
	return purge.Clone(), nil
}

// ReceiveLSP applies strict sequence-number and checksum rules to one LSP.
//
// A locally originated LSP is never accepted from the network: if the received
// copy is newer, altered, or purged, the original payload is re-originated at
// max(local, received)+1 and returned in Updates and SelfHealed.
func (s *Synchronizer) ReceiveLSP(level Level, lsp LSP) (SyncResult, error) {
	if !level.Valid() {
		return SyncResult{}, fmt.Errorf("%w: %d", ErrLevelMismatch, level)
	}
	if err := lsp.Validate(); err != nil {
		return SyncResult{}, err
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	db, _ := s.LSDB(level)
	if lsp.LSPID.SystemID == s.localSystemID {
		return s.receiveOwnLSPLocked(level, db, lsp)
	}
	return receiveRemoteLSPLocked(db, lsp)
}

func (s *Synchronizer) receiveOwnLSPLocked(level Level, db *LSDB, received LSP) (SyncResult, error) {
	key := localKey{level: level, id: received.LSPID}
	if _, ok := s.local[key]; !ok {
		return SyncResult{}, fmt.Errorf("%w: %s", ErrNotLocalOrigin, received.LSPID)
	}
	current, exists := db.Get(received.LSPID)
	if exists && received.SeqNum < current.SeqNum {
		return SyncResult{Updates: []LSP{current.Clone()}}, nil
	}
	if exists && received.SeqNum == current.SeqNum &&
		received.Checksum == current.Checksum && !received.IsPurge() &&
		!current.IsPurge() {
		return SyncResult{}, nil
	}

	healed, err := s.selfHealLocked(level, received.LSPID, received.SeqNum)
	if err != nil {
		return SyncResult{}, err
	}
	return SyncResult{
		Updates:    []LSP{healed},
		SelfHealed: []LSP{healed},
	}, nil
}

func (s *Synchronizer) selfHealLocked(level Level, id LSPID, observedSeq uint32) (LSP, error) {
	key := localKey{level: level, id: id}
	template, ok := s.local[key]
	if !ok {
		return LSP{}, fmt.Errorf("%w: %s", ErrNotLocalOrigin, id)
	}
	db, _ := s.LSDB(level)
	current, exists := db.Get(id)
	base := observedSeq
	if exists && current.SeqNum > base {
		base = current.SeqNum
	}
	next, err := NextSequence(base)
	if err != nil {
		return LSP{}, err
	}
	healed := template.Clone()
	healed.SeqNum = next
	if healed.RemainingLifetime == 0 {
		healed.RemainingLifetime = DefaultRemainingLifetime
	}
	healed.Seal()
	if _, err := db.Put(healed); err != nil {
		return LSP{}, err
	}
	s.local[key] = healed.Clone()
	return healed.Clone(), nil
}

func receiveRemoteLSPLocked(db *LSDB, received LSP) (SyncResult, error) {
	current, exists := db.Get(received.LSPID)
	if !exists {
		if _, err := db.Put(received); err != nil {
			return SyncResult{}, err
		}
		return SyncResult{Accepted: true, Updates: []LSP{received.Clone()}}, nil
	}

	switch {
	case received.SeqNum > current.SeqNum:
		if _, err := db.Put(received); err != nil {
			return SyncResult{}, err
		}
		return SyncResult{Accepted: true, Updates: []LSP{received.Clone()}}, nil
	case received.SeqNum < current.SeqNum:
		return SyncResult{Updates: []LSP{current.Clone()}}, nil
	}

	if received.Checksum != current.Checksum {
		return SyncResult{Requests: []SNPEntry{EntryFromLSP(received)}}, nil
	}
	if received.IsPurge() && !current.IsPurge() {
		installed, err := db.Put(received)
		if err != nil {
			return SyncResult{}, err
		}
		if installed {
			return SyncResult{Accepted: true, Updates: []LSP{received.Clone()}}, nil
		}
		return SyncResult{}, nil
	}
	if current.IsPurge() && !received.IsPurge() {
		return SyncResult{Updates: []LSP{current.Clone()}}, nil
	}
	installed, err := db.Put(received)
	if err != nil {
		return SyncResult{}, err
	}
	return SyncResult{Accepted: installed}, nil
}

// ReceiveCSNP compares a complete remote LSDB summary with the local LSDB.
// It returns newer local LSPs to flood and newer/missing remote LSPs to request
// in a PSNP.  Complete summaries also trigger updates for local LSPs the remote
// summary omitted.
func (s *Synchronizer) ReceiveCSNP(csnp CSNP) (SyncResult, error) {
	if err := csnp.Validate(); err != nil {
		return SyncResult{}, err
	}
	return s.receiveSummary(csnp.Level, csnp.Entries, true)
}

// ReceivePSNP compares a partial remote summary.  As with a CSNP, local-newer
// entries produce LSP updates and remote-newer entries produce PSNP requests,
// but absence from a PSNP does not imply that the remote lacks an LSP.
func (s *Synchronizer) ReceivePSNP(psnp PSNP) (SyncResult, error) {
	if err := psnp.Validate(); err != nil {
		return SyncResult{}, err
	}
	return s.receiveSummary(psnp.Level, psnp.Entries, false)
}

func (s *Synchronizer) receiveSummary(level Level, remote []SNPEntry, complete bool) (SyncResult, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	db, _ := s.LSDB(level)
	localLSPs := db.Entries()
	localByID := make(map[LSPID]LSP, len(localLSPs))
	for _, lsp := range localLSPs {
		localByID[lsp.LSPID] = lsp
	}
	remoteByID := make(map[LSPID]SNPEntry, len(remote))
	for _, entry := range remote {
		remoteByID[entry.LSPID] = entry
	}

	updates := make(map[LSPID]LSP)
	requests := make(map[LSPID]SNPEntry)
	selfHealed := make(map[LSPID]LSP)
	addUpdate := func(lsp LSP) {
		if previous, ok := updates[lsp.LSPID]; !ok || lsp.SeqNum > previous.SeqNum {
			updates[lsp.LSPID] = lsp.Clone()
		}
	}

	for _, entry := range remote {
		local, exists := localByID[entry.LSPID]
		owned := entry.LSPID.SystemID == s.localSystemID
		if owned {
			key := localKey{level: level, id: entry.LSPID}
			if _, isOwned := s.local[key]; isOwned {
				needsHeal := !exists ||
					entry.SeqNum > local.SeqNum ||
					(entry.SeqNum == local.SeqNum &&
						(entry.Checksum != local.Checksum || (entry.IsPurge() && !local.IsPurge())))
				if needsHeal {
					healed, err := s.selfHealLocked(level, entry.LSPID, entry.SeqNum)
					if err != nil {
						return SyncResult{}, err
					}
					addUpdate(healed)
					selfHealed[healed.LSPID] = healed
					delete(requests, healed.LSPID)
					continue
				}
				if exists && entry.SeqNum < local.SeqNum {
					addUpdate(local)
				}
				if exists && !complete && entry.SeqNum == local.SeqNum && !local.IsPurge() {
					// A PSNP can be an explicit request for an LSP at an
					// equal sequence number.  Supplying it is what completes
					// the missing-side fill after a CSNP exchange.
					addUpdate(local)
				}
				continue
			}
			if exists {
				// A local-system LSP that this synchronizer does not own must
				// never be learned from a peer.  Flood the known good copy.
				addUpdate(local)
			}
			continue
		}

		if !exists {
			if !entry.IsPurge() {
				requests[entry.LSPID] = entry
			}
			continue
		}
		switch {
		case local.SeqNum < entry.SeqNum:
			requests[entry.LSPID] = entry
		case local.SeqNum > entry.SeqNum:
			addUpdate(local)
		case local.Checksum != entry.Checksum:
			requests[entry.LSPID] = entry
		case entry.IsPurge() && !local.IsPurge():
			purge := local.Purge()
			if _, err := db.Put(purge); err != nil {
				return SyncResult{}, err
			}
			addUpdate(purge)
		case local.IsPurge() && !entry.IsPurge():
			addUpdate(local)
		case !complete && !local.IsPurge():
			// Equal-sequence PSNP entry: satisfy the peer's request.
			addUpdate(local)
		}
	}

	if complete {
		for _, lsp := range localLSPs {
			if _, advertised := remoteByID[lsp.LSPID]; !advertised {
				addUpdate(lsp)
			}
		}
	}

	result := SyncResult{}
	for _, lsp := range updates {
		result.Updates = append(result.Updates, lsp)
	}
	sort.Slice(result.Updates, func(i, j int) bool {
		return result.Updates[i].LSPID.Compare(result.Updates[j].LSPID) < 0
	})
	for _, entry := range requests {
		result.Requests = append(result.Requests, entry)
	}
	sortSNPEntries(result.Requests)
	for _, lsp := range selfHealed {
		result.SelfHealed = append(result.SelfHealed, lsp)
	}
	sort.Slice(result.SelfHealed, func(i, j int) bool {
		return result.SelfHealed[i].LSPID.Compare(result.SelfHealed[j].LSPID) < 0
	})
	return result, nil
}

// BuildCSNP returns a complete summary of the local database at level.
func (s *Synchronizer) BuildCSNP(level Level) (CSNP, error) {
	db, err := s.LSDB(level)
	if err != nil {
		return CSNP{}, err
	}
	return NewCSNP(level, db.Entries()), nil
}

// BuildPSNP returns a partial summary from explicit entries.
func (s *Synchronizer) BuildPSNP(level Level, entries []SNPEntry) (PSNP, error) {
	if !level.Valid() {
		return PSNP{}, fmt.Errorf("%w: %d", ErrLevelMismatch, level)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	filtered := make([]SNPEntry, 0, len(entries))
	for _, entry := range entries {
		if entry.LSPID.SystemID == s.localSystemID {
			if _, ok := s.local[localKey{level: level, id: entry.LSPID}]; !ok {
				continue
			}
		}
		filtered = append(filtered, entry)
	}
	return NewPSNP(level, filtered), nil
}

// BuildPSNPFor returns a partial summary for the named local LSPs.
func (s *Synchronizer) BuildPSNPFor(level Level, ids []LSPID) (PSNP, error) {
	db, err := s.LSDB(level)
	if err != nil {
		return PSNP{}, err
	}
	entries := make([]SNPEntry, 0, len(ids))
	for _, id := range ids {
		if lsp, ok := db.Get(id); ok {
			entries = append(entries, EntryFromLSP(lsp))
		}
	}
	return NewPSNP(level, entries), nil
}

// LSPsForPSNP returns the local LSPs needed to satisfy PSNP requests.  An entry
// with sequence number zero is a wildcard request; otherwise a local copy at
// least as new as the request is returned.
func (s *Synchronizer) LSPsForPSNP(level Level, requests []SNPEntry) ([]LSP, error) {
	db, err := s.LSDB(level)
	if err != nil {
		return nil, err
	}
	seen := make(map[LSPID]bool)
	out := make([]LSP, 0, len(requests))
	for _, request := range requests {
		if seen[request.LSPID] {
			continue
		}
		lsp, ok := db.Get(request.LSPID)
		if !ok || (request.SeqNum != 0 && lsp.SeqNum < request.SeqNum) {
			continue
		}
		seen[request.LSPID] = true
		out = append(out, lsp)
	}
	sort.Slice(out, func(i, j int) bool {
		return out[i].LSPID.Compare(out[j].LSPID) < 0
	})
	return out, nil
}
