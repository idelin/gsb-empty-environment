package wal

import (
	"bytes"
	"sync"
)

// memDB is an in-memory BlockStore used by the tests.
type memDB struct {
	mu       sync.Mutex
	pageSize uint32
	pages    map[uint32][]byte
	count    uint32
}

func newMemDB(pageSize uint32) *memDB {
	return &memDB{pageSize: pageSize, pages: make(map[uint32][]byte)}
}

func (m *memDB) ReadPage(pgno uint32, buf []byte) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.pages[pgno]
	if !ok {
		return ErrPageNotFound
	}
	copy(buf, p)
	return nil
}

func (m *memDB) WritePage(pgno uint32, buf []byte) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.pages[pgno] = append([]byte(nil), buf...)
	if pgno > m.count {
		m.count = pgno
	}
	return nil
}

func (m *memDB) SetPageCount(n uint32) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	for pgno := range m.pages {
		if pgno > n {
			delete(m.pages, pgno)
		}
	}
	m.count = n
	return nil
}

func (m *memDB) PageCount() uint32 {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.count
}

func (m *memDB) equalPage(pgno uint32, want []byte) bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	return bytes.Equal(m.pages[pgno], want)
}

func testPage(size uint32, b byte) []byte {
	p := make([]byte, size)
	for i := range p {
		p[i] = b
	}
	return p
}
