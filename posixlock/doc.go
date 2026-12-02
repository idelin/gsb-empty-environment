// Package posixlock implements an importable, in-process POSIX fcntl byte-range
// advisory lock manager using only the Go standard library.
//
// A Flock describes a closed inclusive byte interval [Start, Start+Len-1].
// Len == 0 means that the range extends from Start through end-of-file.
// PID is the stable POSIX process/owner identity used by the lock manager.
//
// FileLocker manages one file/inode. Manager maintains a registry of
// FileLocker values keyed by storage path, inode number, or another stable
// resource identifier.
package posixlock
