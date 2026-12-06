package tftpsec

import (
	"io"
	"os"
	"path/filepath"
	"syscall"
)

// ReadFile is the server-side readable handle for a TFTP read transfer.
// ReaderAt lets the state machine re-read blocks for timer-driven
// retransmission without keeping the whole file in memory.
type ReadFile interface {
	io.ReaderAt
	io.Closer
	Size() int64
}

// WriteFile is the server-side writable handle for a TFTP write transfer.
type WriteFile interface {
	io.Writer
	io.Closer
}

// FileSystem is the storage backend used by Engine. Implementations must map
// the untrusted TFTP filename through ResolvePath (or implement NameResolver
// so the engine can reject traversal before opening anything).
type FileSystem interface {
	OpenRead(name string) (ReadFile, error)
	OpenWrite(name string, sizeHint int64) (WriteFile, error)
}

// NameResolver is optionally implemented by FileSystem backends that want
// the engine to perform root-boundary validation before opening files.
// RootFS implements it.
type NameResolver interface {
	ResolveName(name string) (string, error)
}

// RootFS is a FileSystem backed by a single local directory. Every requested
// filename is passed through ResolvePath so traversal cannot escape root.
// Writes create or truncate the target with mode 0o644; parent directories
// must already exist.
type RootFS struct {
	root string
}

// NewRootFS creates a RootFS rooted at root. The directory must exist.
func NewRootFS(root string) (*RootFS, error) {
	abs, err := filepath.Abs(root)
	if err != nil {
		return nil, err
	}
	info, err := os.Stat(abs)
	if err != nil {
		return nil, err
	}
	if !info.IsDir() {
		return nil, &os.PathError{Op: "root", Path: abs, Err: os.ErrInvalid}
	}
	return &RootFS{root: abs}, nil
}

// Root returns the absolute root directory.
func (f *RootFS) Root() string { return f.root }

// ResolveName implements NameResolver.
func (f *RootFS) ResolveName(name string) (string, error) {
	return ResolvePath(f.root, name)
}

// OpenRead opens name for reading after strict path validation.
func (f *RootFS) OpenRead(name string) (ReadFile, error) {
	full, err := ResolvePath(f.root, name)
	if err != nil {
		return nil, err
	}
	file, err := os.Open(full)
	if err != nil {
		return nil, err
	}
	info, err := file.Stat()
	if err != nil {
		_ = file.Close()
		return nil, err
	}
	if info.IsDir() {
		_ = file.Close()
		return nil, &os.PathError{Op: "read", Path: name, Err: syscall.EISDIR}
	}
	return &rootReadFile{File: file, size: info.Size()}, nil
}

// OpenWrite creates or truncates name after strict path validation. sizeHint
// is the optional tsize value from the WRQ and may be zero.
func (f *RootFS) OpenWrite(name string, _ int64) (WriteFile, error) {
	full, err := ResolvePath(f.root, name)
	if err != nil {
		return nil, err
	}
	file, err := os.OpenFile(full, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o644)
	if err != nil {
		return nil, err
	}
	return &rootWriteFile{File: file}, nil
}

type rootReadFile struct {
	*os.File
	size int64
}

func (f *rootReadFile) Size() int64 { return f.size }

type rootWriteFile struct {
	*os.File
}
