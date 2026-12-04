// Package snapshotter re-exports the implementation in the snapshotter
// subpackage so that the module can be imported at its module path.
package snapshotter

import impl "prescreen.local/ps-95122762bd/snapshotter"

type (
	Snapshotter     = impl.Snapshotter
	Snapshot        = impl.Snapshot
	Lease           = impl.Lease
	Mount           = impl.Mount
	State           = impl.State
	SnapshotOptions = impl.SnapshotOptions
	Option          = impl.Option
	Config          = impl.Config
	LayerUsage      = impl.LayerUsage
	RootUsage       = impl.RootUsage
	UsageReport     = impl.UsageReport
	GCResult        = impl.GCResult
)

const (
	Active    = impl.Active
	Committed = impl.Committed
	View      = impl.View

	KindActive    = impl.KindActive
	KindCommitted = impl.KindCommitted
	KindView      = impl.KindView

	StateActive    = impl.StateActive
	StateCommitted = impl.StateCommitted
	StateView      = impl.StateView

	MountTypeOverlay = impl.MountTypeOverlay
	MountTypeBind    = impl.MountTypeBind
	LabelGCRef       = impl.LabelGCRef
)

var (
	ErrNotFound        = impl.ErrNotFound
	ErrAlreadyExists   = impl.ErrAlreadyExists
	ErrInvalidState    = impl.ErrInvalidState
	ErrInvalidParent   = impl.ErrInvalidParent
	ErrParentNotFound  = impl.ErrParentNotFound
	ErrHasChildren     = impl.ErrHasChildren
	ErrInvalidArgument = impl.ErrInvalidArgument
	ErrLeaseNotFound   = impl.ErrLeaseNotFound
	ErrLeaseExpired    = impl.ErrLeaseExpired
)

var (
	New            = impl.New
	NewSnapshotter = impl.NewSnapshotter
	NewWithClock   = impl.NewWithClock
	NewWithConfig  = impl.NewWithConfig
	WithLease      = impl.WithLease
	WithLabel      = impl.WithLabel
	WithLabels     = impl.WithLabels
)
