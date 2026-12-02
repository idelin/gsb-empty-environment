package msrp

import (
	"sync"
)

// PartyBinding binds one authenticated communication party to the MSRP
// session identifiers it owns (the session-id segment of its Path URIs).
type PartyBinding struct {
	// Principal is the authenticated identity (user/device/account id).
	Principal string
	// SessionIDs are the MSRP session identifiers owned by this party.
	SessionIDs []string
}

// ConnectionBinding is the authorization record for one relay connection.
//
// On a relay leg, frames arriving on ConnID carry the authenticated peer's
// path in From-Path (Local) and the counterpart's path in To-Path (Remote).
// Both session sets must belong to the authenticated communicating pair.
type ConnectionBinding struct {
	// ConnID is the stable authorized-connection identifier used as the
	// first component of the reassembly isolation key.
	ConnID string
	// Local is the party authenticated on this connection (From-Path).
	Local PartyBinding
	// Remote is the authenticated counterpart party (To-Path).
	Remote PartyBinding
}

// SessionRegistry is the concurrency-safe session registration / path
// authorization table.
type SessionRegistry struct {
	mu    sync.RWMutex
	conns map[string]*ConnectionBinding
}

// NewSessionRegistry creates an empty registry.
func NewSessionRegistry() *SessionRegistry {
	return &SessionRegistry{conns: make(map[string]*ConnectionBinding)}
}

// Bind registers or replaces the authorization for a connection. It copies
// the session slices so later caller mutation cannot affect the registry.
func (r *SessionRegistry) Bind(binding *ConnectionBinding) error {
	if binding == nil {
		return newViolation(CodeBadHeader, "", "nil connection binding")
	}
	if binding.ConnID == "" {
		return newViolation(CodeBadHeader, "", "connection binding requires a non-empty ConnID")
	}
	if len(binding.Local.SessionIDs) == 0 || len(binding.Remote.SessionIDs) == 0 {
		return newViolation(CodeBadHeader, binding.ConnID,
			"connection binding %q requires at least one Local and one Remote session id", binding.ConnID)
	}
	cp := &ConnectionBinding{
		ConnID: binding.ConnID,
		Local:  PartyBinding{Principal: binding.Local.Principal, SessionIDs: append([]string(nil), binding.Local.SessionIDs...)},
		Remote: PartyBinding{Principal: binding.Remote.Principal, SessionIDs: append([]string(nil), binding.Remote.SessionIDs...)},
	}
	r.mu.Lock()
	r.conns[binding.ConnID] = cp
	r.mu.Unlock()
	return nil
}

// BindPair is a convenience wrapper around Bind for the common relay case.
func (r *SessionRegistry) BindPair(connID string, localSessions, remoteSessions []string) error {
	return r.Bind(&ConnectionBinding{
		ConnID: connID,
		Local:  PartyBinding{SessionIDs: localSessions},
		Remote: PartyBinding{SessionIDs: remoteSessions},
	})
}

// Unbind removes a connection authorization.
func (r *SessionRegistry) Unbind(connID string) {
	r.mu.Lock()
	delete(r.conns, connID)
	r.mu.Unlock()
}

// HasConnection reports whether connID has an active binding.
func (r *SessionRegistry) HasConnection(connID string) bool {
	r.mu.RLock()
	defer r.mu.RUnlock()
	_, ok := r.conns[connID]
	return ok
}

func containsSession(set []string, want string) bool {
	for _, s := range set {
		if s == want {
			return true
		}
	}
	return false
}

// VerifyPaths enforces that FromSession belongs to the Local party and
// ToSession belongs to the Remote party bound to connID. It returns an
// *AuthError wrapping ErrUnknownConnection or ErrPathNotAuthorized.
func (r *SessionRegistry) VerifyPaths(connID, toSession, fromSession string) error {
	r.mu.RLock()
	binding, ok := r.conns[connID]
	r.mu.RUnlock()
	if !ok {
		return &AuthError{ConnID: connID, Direction: "connection", Reason: ErrUnknownConnection}
	}
	if fromSession == "" || !containsSession(binding.Local.SessionIDs, fromSession) {
		return &AuthError{
			ConnID: connID, Direction: "From-Path", SessionID: fromSession,
			Reason: ErrPathNotAuthorized,
		}
	}
	if toSession == "" || !containsSession(binding.Remote.SessionIDs, toSession) {
		return &AuthError{
			ConnID: connID, Direction: "To-Path", SessionID: toSession,
			Reason: ErrPathNotAuthorized,
		}
	}
	return nil
}

// VerifyFrame validates the path URIs carried by a decoded frame.
func (r *SessionRegistry) VerifyFrame(connID string, frame *Frame) error {
	if frame == nil || frame.ToPath == nil || frame.FromPath == nil {
		return &AuthError{ConnID: connID, Direction: "frame", Reason: ErrInvalidFrame}
	}
	return r.VerifyPaths(connID, frame.ToPath.SessionID, frame.FromPath.SessionID)
}

// ConnectionCount returns the number of registered connections.
func (r *SessionRegistry) ConnectionCount() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.conns)
}
