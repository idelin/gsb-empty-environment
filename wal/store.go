package wal

import (
	"errors"
	"fmt"
	"io"
	"os"
	"sync"
)

var (
	// ErrPageNotFound is returned when neither the WAL nor the main database
	// contains the requested page.
	ErrPageNotFound = errors.New("wal: page not found")
)

// BlockStore is the page-oriented main database that backs WAL fallbacks and
// receives checkpointed pages. FileDB is the on-disk implementation; tests
// may supply an in-memory implementation.
type BlockStore interface {
	ReadPage(pgno uint32, buf []byte) error
	WritePage(pgno uint32, buf []byte) error
	// SetPageCount grows or shrinks the database to n pages.
	SetPageCount(n uint32) error
	PageCount() uint32
}

// FileDB is an os.File backed BlockStore for the main database file.
type FileDB struct {
	mu       sync.Mutex
	f        *os.File
	pageSize uint32
	pages    uint32
}

// OpenFileDB opens (creating if needed) a main database file.
func OpenFileDB(path string, pageSize uint32) (*FileDB, error) {
	if !validPageSize(pageSize) {
		return nil, fmt.Errorf("%w: %d", ErrBadPageSize, pageSize)
	}
	f, err := os.OpenFile(path, os.O_RDWR|os.O_CREATE, 0o644)
	if err != nil {
		return nil, err
	}
	st, err := f.Stat()
	if err != nil {
		f.Close()
		return nil, err
	}
	db := &FileDB{f: f, pageSize: pageSize}
	if st.Size() > 0 {
		db.pages = uint32(st.Size() / int64(pageSize))
	}
	return db, nil
}

func (d *FileDB) ReadPage(pgno uint32, buf []byte) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if pgno == 0 || pgno > d.pages {
		return ErrPageNotFound
	}
	if uint32(len(buf)) != d.pageSize {
		return fmt.Errorf("wal: ReadPage buffer size %d, want %d", len(buf), d.pageSize)
	}
	_, err := d.f.ReadAt(buf, int64(pgno-1)*int64(d.pageSize))
	if errors.Is(err, io.EOF) {
		return ErrPageNotFound
	}
	return err
}

func (d *FileDB) WritePage(pgno uint32, buf []byte) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if pgno == 0 {
		return errors.New("wal: page number 0 is reserved")
	}
	if uint32(len(buf)) != d.pageSize {
		return fmt.Errorf("wal: WritePage buffer size %d, want %d", len(buf), d.pageSize)
	}
	if _, err := d.f.WriteAt(buf, int64(pgno-1)*int64(d.pageSize)); err != nil {
		return err
	}
	if pgno > d.pages {
		d.pages = pgno
	}
	return nil
}

func (d *FileDB) SetPageCount(n uint32) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if err := d.f.Truncate(int64(n) * int64(d.pageSize)); err != nil {
		return err
	}
	d.pages = n
	return nil
}

func (d *FileDB) PageCount() uint32 {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.pages
}

// Close releases the underlying file descriptor.
func (d *FileDB) Close() error {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.f.Close()
}
