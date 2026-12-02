package posixlock

import (
	"context"
	"sync"
)

// Manager is a registry of independent byte-range lock spaces keyed by a stable
// file or storage resource identifier.
type Manager struct {
	mu    sync.Mutex
	files map[string]*FileLocker
}

// NewManager creates an empty lock manager.
func NewManager() *Manager {
	return &Manager{files: make(map[string]*FileLocker)}
}

// LockManager is the task-oriented alias for Manager.
type LockManager = Manager

// NewLockManager creates an empty lock manager.
func NewLockManager() *LockManager {
	return NewManager()
}

// File returns the lock space for resource, creating it on first use.
func (m *Manager) File(resource string) *FileLocker {
	m.mu.Lock()
	defer m.mu.Unlock()

	file := m.files[resource]
	if file == nil {
		file = NewFileLocker()
		m.files[resource] = file
	}
	return file
}

// Fcntl dispatches F_GETLK, F_SETLK, and F_SETLKW using the POSIX-style
// Flock structure. F_SETLKW uses context.Background; use FcntlContext for
// cancellation.
func (m *Manager) Fcntl(resource string, cmd Command, lk *Flock) error {
	return m.FcntlContext(context.Background(), resource, cmd, lk)
}

// FcntlContext is Fcntl with a context for blocking F_SETLKW requests.
func (m *Manager) FcntlContext(ctx context.Context, resource string, cmd Command, lk *Flock) error {
	if lk == nil {
		return ErrInvalidRequest
	}
	file := m.File(resource)

	switch cmd {
	case F_GETLK:
		return file.GetLK(lk)
	case F_SETLK:
		return file.SetLK(*lk)
	case F_SETLKW:
		return file.SetLKW(ctx, *lk)
	default:
		return ErrInvalidRequest
	}
}
