package pcepsec

import (
	"errors"
	"fmt"
	"net/netip"
	"sort"
	"sync"
)

var (
	// ErrUnknownSession is returned when a message is submitted for a session
	// that has not been registered.
	ErrUnknownSession = errors.New("pcepsec: unknown session")
	// ErrSessionExists is returned by AddSession for a duplicate session ID.
	ErrSessionExists = errors.New("pcepsec: session already exists")
	// ErrInvalidSession is returned when session registration data is empty.
	ErrInvalidSession = errors.New("pcepsec: session ID, tenant, and PCC ID must be non-empty")
)

type lspKey struct {
	tenant string
	pccID  string
	plspID uint32
}

type nameKey struct {
	tenant string
	pccID  string
	name   string
}

type lspState struct {
	tenant           string
	pccID            string
	sessionID        string
	plspID           uint32
	delegated        bool
	pceInitiated     bool
	symbolicPathName string
}

type nameRef struct {
	sessionID    string
	plspID       uint32
	pceInitiated bool
}

type pendingSRP struct {
	id       uint32
	plspID   uint32
	kind     MessageType
	symbolic string
}

type sessionState struct {
	id           string
	tenant       string
	pccID        string
	opened       bool
	capabilities Capabilities
	pendingSRP   map[uint32]pendingSRP
}

// Manager owns PCEP session capabilities, LSP delegation records, pending
// SRP requests, and tenant routing policy. It is safe for concurrent use.
type Manager struct {
	mu       sync.Mutex
	sessions map[string]*sessionState
	lsps     map[lspKey]*lspState
	names    map[nameKey]nameRef
	policies map[string]TenantPolicy
}

// Verifier is a descriptive alias for Manager.
type Verifier = Manager

// NewManager creates an empty PCEP security manager.
func NewManager() *Manager {
	return &Manager{
		sessions: make(map[string]*sessionState),
		lsps:     make(map[lspKey]*lspState),
		names:    make(map[nameKey]nameRef),
		policies: make(map[string]TenantPolicy),
	}
}

// NewVerifier creates an empty PCEP security verifier.
func NewVerifier() *Manager {
	return NewManager()
}

// AddSession registers a transport-authenticated PCC session. Tenant and PCC
// identity are supplied by the controller's authentication layer, not by the
// PCEP wire header.
func (m *Manager) AddSession(sessionID, tenant, pccID string) error {
	if sessionID == "" || tenant == "" || pccID == "" {
		return ErrInvalidSession
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, exists := m.sessions[sessionID]; exists {
		return ErrSessionExists
	}
	m.sessions[sessionID] = &sessionState{
		id:         sessionID,
		tenant:     tenant,
		pccID:      pccID,
		pendingSRP: make(map[uint32]pendingSRP),
	}
	return nil
}

// RemoveSession unregisters a session and revokes all delegations owned by it.
// LSP records remain available for audit but cannot be updated by a future
// session unless that PCC explicitly reports D=1 again.
func (m *Manager) RemoveSession(sessionID string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	_, exists := m.sessions[sessionID]
	if !exists {
		return
	}
	delete(m.sessions, sessionID)
	for _, lsp := range m.lsps {
		if lsp.sessionID == sessionID {
			lsp.delegated = false
		}
	}
}

// Session returns a snapshot of a registered session.
func (m *Manager) Session(sessionID string) (SessionInfo, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	session, ok := m.sessions[sessionID]
	if !ok {
		return SessionInfo{}, false
	}
	lspCount := 0
	for _, lsp := range m.lsps {
		if lsp.sessionID == sessionID {
			lspCount++
		}
	}
	return SessionInfo{
		ID:           session.id,
		Tenant:       session.tenant,
		PCCID:        session.pccID,
		Opened:       session.opened,
		Capabilities: session.capabilities,
		PendingSRP:   len(session.pendingSRP),
		LSPs:         lspCount,
	}, true
}

// Sessions returns snapshots of all sessions sorted by session ID.
func (m *Manager) Sessions() []SessionInfo {
	m.mu.Lock()
	defer m.mu.Unlock()
	result := make([]SessionInfo, 0, len(m.sessions))
	for id, session := range m.sessions {
		lspCount := 0
		for _, lsp := range m.lsps {
			if lsp.sessionID == id {
				lspCount++
			}
		}
		result = append(result, SessionInfo{
			ID:           id,
			Tenant:       session.tenant,
			PCCID:        session.pccID,
			Opened:       session.opened,
			Capabilities: session.capabilities,
			PendingSRP:   len(session.pendingSRP),
			LSPs:         lspCount,
		})
	}
	sort.Slice(result, func(i, j int) bool { return result[i].ID < result[j].ID })
	return result
}

// SetTenantPolicy installs routing exclusions for a tenant. The policy is
// copied so the caller may reuse slices after this call.
func (m *Manager) SetTenantPolicy(tenant string, policy TenantPolicy) error {
	if tenant == "" {
		return errors.New("pcepsec: tenant must be non-empty")
	}
	for _, prefix := range policy.ExcludedPrefixes {
		if !prefix.IsValid() {
			return fmt.Errorf("pcepsec: invalid excluded prefix %q", prefix)
		}
	}
	copied := TenantPolicy{
		ExcludedPrefixes: append([]netip.Prefix(nil), policy.ExcludedPrefixes...),
		ExcludedASNs:     append([]uint32(nil), policy.ExcludedASNs...),
		AllowAdvisoryXRO: policy.AllowAdvisoryXRO,
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	m.policies[tenant] = copied
	return nil
}

// TenantPolicy returns a copy of the policy installed for tenant.
func (m *Manager) TenantPolicy(tenant string) (TenantPolicy, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	policy, ok := m.policies[tenant]
	if !ok {
		return TenantPolicy{}, false
	}
	return TenantPolicy{
		ExcludedPrefixes: append([]netip.Prefix(nil), policy.ExcludedPrefixes...),
		ExcludedASNs:     append([]uint32(nil), policy.ExcludedASNs...),
		AllowAdvisoryXRO: policy.AllowAdvisoryXRO,
	}, true
}

// LookupLSP returns a delegation-table entry.
func (m *Manager) LookupLSP(tenant, pccID string, plspID uint32) (LSPRecord, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	lsp, ok := m.lsps[lspKey{tenant: tenant, pccID: pccID, plspID: plspID}]
	if !ok {
		return LSPRecord{}, false
	}
	return lsp.record(), true
}

// Delegations returns all LSP records sorted by tenant, PCC ID, and PLSP-ID.
func (m *Manager) Delegations() []LSPRecord {
	m.mu.Lock()
	defer m.mu.Unlock()
	result := make([]LSPRecord, 0, len(m.lsps))
	for _, lsp := range m.lsps {
		result = append(result, lsp.record())
	}
	sort.Slice(result, func(i, j int) bool {
		if result[i].Tenant != result[j].Tenant {
			return result[i].Tenant < result[j].Tenant
		}
		if result[i].PCCID != result[j].PCCID {
			return result[i].PCCID < result[j].PCCID
		}
		return result[i].PLSPID < result[j].PLSPID
	})
	return result
}

// PendingSRPIDs returns the unclosed SRP IDs for a session.
func (m *Manager) PendingSRPIDs(sessionID string) []uint32 {
	m.mu.Lock()
	defer m.mu.Unlock()
	session, ok := m.sessions[sessionID]
	if !ok {
		return nil
	}
	result := make([]uint32, 0, len(session.pendingSRP))
	for id := range session.pendingSRP {
		result = append(result, id)
	}
	sort.Slice(result, func(i, j int) bool { return result[i] < result[j] })
	return result
}

func (l *lspState) record() LSPRecord {
	return LSPRecord{
		Tenant:           l.tenant,
		PCCID:            l.pccID,
		SessionID:        l.sessionID,
		PLSPID:           l.plspID,
		Delegated:        l.delegated,
		PCEInitiated:     l.pceInitiated,
		SymbolicPathName: l.symbolicPathName,
	}
}
