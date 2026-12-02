// Package mvto re-exports the MVTO engine from the mvto subpackage so both
// module-root and subpackage imports expose the same API.
package mvto

import (
	engine "prescreen.local/ps-02f99089ae/mvto"
)

type (
	DB            = engine.DB
	Transaction   = engine.Transaction
	Timestamp     = engine.Timestamp
	TransactionID = engine.TransactionID
	Status        = engine.Status
	ReadResult    = engine.ReadResult
	VersionInfo   = engine.VersionInfo
	WaitEdge      = engine.WaitEdge
	Stats         = engine.Stats
)

const (
	StatusActive    = engine.StatusActive
	StatusWaiting   = engine.StatusWaiting
	StatusCommitted = engine.StatusCommitted
	StatusAborted   = engine.StatusAborted
)

var (
	ErrNotFound = engine.ErrNotFound
	ErrAborted  = engine.ErrAborted
	ErrConflict = engine.ErrConflict
	ErrDeadlock = engine.ErrDeadlock
	ErrReadOnly = engine.ErrReadOnly
	ErrTxDone   = engine.ErrTxDone
	ErrBusy     = engine.ErrBusy
)

// New creates an empty database.
func New() *DB {
	return engine.New()
}

// NewDB is an alias for New.
func NewDB() *DB {
	return engine.NewDB()
}
