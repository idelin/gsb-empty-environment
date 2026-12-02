package posixlock

import "syscall"

// LockType is the POSIX fcntl lock type. The numeric values match Linux and
// the POSIX constants.
type LockType int

const (
	F_RDLCK LockType = 0
	F_WRLCK LockType = 1
	F_UNLCK LockType = 2
)

// Command is the subset of fcntl commands implemented by this package.
type Command int

const (
	F_GETLK  Command = 5
	F_SETLK  Command = 6
	F_SETLKW Command = 7
)

const (
	EAGAIN  = syscall.EAGAIN
	EDEADLK = syscall.EDEADLK
	EINVAL  = syscall.EINVAL
)

var (
	ErrConflict        error = EAGAIN
	ErrDeadlockAvoided error = EDEADLK
	ErrInvalidRequest  error = EINVAL
)

// Owner identifies the process or lock principal that owns a record lock.
type Owner int

// Flock is the Go equivalent of struct flock for the implemented fields.
type Flock struct {
	Type  LockType
	Start uint64
	Len   uint64
	PID   Owner
}

// LockInfo is a copy of one granted normalized lock interval.
type LockInfo struct {
	PID   Owner
	Type  LockType
	Start uint64
	Len   uint64
}

// WaiterInfo is a copy of one queued blocking request in queue order.
type WaiterInfo struct {
	ID    uint64
	PID   Owner
	Type  LockType
	Start uint64
	Len   uint64
}
