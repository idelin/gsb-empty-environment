package tus

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"time"
)

var (
	errNotFound         = errors.New("upload not found")
	errOffsetConflict   = errors.New("upload offset conflict")
	errChecksumMismatch = errors.New("checksum mismatch")
	errTooLarge         = errors.New("upload exceeds declared length")
	errImmutable        = errors.New("upload is immutable")
	errLengthLocked     = errors.New("upload length is already set")
	errLengthTooSmall   = errors.New("upload length is smaller than current offset")
	errCorrupt          = errors.New("upload data is inconsistent")
	errPayloadLength    = errors.New("request payload length mismatch")
	errInvalidPart      = errors.New("invalid concatenation part")
	errPartInUse        = errors.New("concatenation part is already in use")
)

type uploadMeta struct {
	ID       string     `json:"id"`
	Length   *int64     `json:"length,omitempty"`
	Offset   int64      `json:"offset"`
	Metadata string     `json:"metadata,omitempty"`
	Concat   string     `json:"concat,omitempty"`
	Parts    []string   `json:"parts,omitempty"`
	PartURLs []string   `json:"part_urls,omitempty"`
	Frozen   bool       `json:"frozen,omitempty"`
	Created  time.Time  `json:"created"`
	Expires  *time.Time `json:"expires,omitempty"`
}

func (m *uploadMeta) clone() *uploadMeta {
	c := *m
	if m.Length != nil {
		length := *m.Length
		c.Length = &length
	}
	if m.Expires != nil {
		expires := *m.Expires
		c.Expires = &expires
	}
	c.Parts = append([]string(nil), m.Parts...)
	c.PartURLs = append([]string(nil), m.PartURLs...)
	return &c
}

func expired(m *uploadMeta, now time.Time) bool {
	return m.Expires != nil && !m.Expires.After(now)
}

type keyEntry struct {
	mu   sync.Mutex
	refs int
}

type keyLocker struct {
	mu      sync.Mutex
	entries map[string]*keyEntry
}

func (k *keyLocker) acquire(ids ...string) func() {
	unique := make(map[string]struct{}, len(ids))
	for _, id := range ids {
		if id != "" {
			unique[id] = struct{}{}
		}
	}
	ordered := make([]string, 0, len(unique))
	for id := range unique {
		ordered = append(ordered, id)
	}
	sort.Strings(ordered)

	k.mu.Lock()
	if k.entries == nil {
		k.entries = make(map[string]*keyEntry)
	}
	held := make([]*keyEntry, 0, len(ordered))
	for _, id := range ordered {
		entry := k.entries[id]
		if entry == nil {
			entry = &keyEntry{}
			k.entries[id] = entry
		}
		entry.refs++
		held = append(held, entry)
	}
	k.mu.Unlock()

	for _, entry := range held {
		entry.mu.Lock()
	}
	return func() {
		for i := len(held) - 1; i >= 0; i-- {
			held[i].mu.Unlock()
		}
		k.mu.Lock()
		for _, id := range ordered {
			entry := k.entries[id]
			entry.refs--
			if entry.refs == 0 {
				delete(k.entries, id)
			}
		}
		k.mu.Unlock()
	}
}

type store struct {
	root  string
	locks keyLocker
}

func newStore(root string) *store {
	return &store{root: root}
}

func (s *store) dir(id string) string {
	return filepath.Join(s.root, id)
}

func (s *store) metaPath(id string) string {
	return filepath.Join(s.dir(id), "meta.json")
}

func (s *store) dataPath(id string) string {
	return filepath.Join(s.dir(id), "data")
}

func (s *store) create(m *uploadMeta) error {
	dir := s.dir(m.ID)
	if err := os.Mkdir(dir, 0o700); err != nil {
		return err
	}
	if m.Concat != concatFinal {
		if err := os.WriteFile(s.dataPath(m.ID), nil, 0o600); err != nil {
			_ = os.RemoveAll(dir)
			return err
		}
	}
	if err := s.save(m.ID, m); err != nil {
		_ = os.RemoveAll(dir)
		return err
	}
	return nil
}

func (s *store) load(id string) (*uploadMeta, error) {
	if !validID(id) {
		return nil, errNotFound
	}
	raw, err := os.ReadFile(s.metaPath(id))
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return nil, errNotFound
		}
		return nil, err
	}
	var m uploadMeta
	if err := json.Unmarshal(raw, &m); err != nil {
		return nil, fmt.Errorf("decode upload metadata: %w", err)
	}
	return &m, nil
}

func (s *store) save(id string, m *uploadMeta) error {
	dir := s.dir(id)
	tmp, err := os.CreateTemp(dir, ".meta-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()

	if err := json.NewEncoder(tmp).Encode(m); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Chmod(tmpName, 0o600); err != nil {
		return err
	}
	if err := os.Rename(tmpName, s.metaPath(id)); err != nil {
		return err
	}
	cleanup = false
	_ = syncDirectory(dir)
	return nil
}

func syncDirectory(dir string) error {
	f, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer f.Close()
	return f.Sync()
}

func (s *store) remove(id string) error {
	if !validID(id) {
		return nil
	}
	err := os.RemoveAll(s.dir(id))
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	return err
}

func (s *store) ensureDataLength(id string, m *uploadMeta) error {
	dataPath := s.dataPath(id)
	info, err := os.Stat(dataPath)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) && m.Offset == 0 {
			return os.WriteFile(dataPath, nil, 0o600)
		}
		return fmt.Errorf("%w: stat data: %v", errCorrupt, err)
	}
	if info.Size() == m.Offset {
		return nil
	}
	if info.Size() > m.Offset {
		if err := truncateSync(dataPath, m.Offset); err != nil {
			return fmt.Errorf("%w: rollback trailing data: %v", errCorrupt, err)
		}
		return nil
	}
	return fmt.Errorf("%w: data is shorter than committed offset", errCorrupt)
}

func truncateSync(path string, size int64) error {
	f, err := os.OpenFile(path, os.O_WRONLY, 0o600)
	if err != nil {
		return err
	}
	if err := f.Truncate(size); err != nil {
		_ = f.Close()
		return err
	}
	if err := f.Sync(); err != nil {
		_ = f.Close()
		return err
	}
	return f.Close()
}

// appendTemp commits a fully staged payload. All checks are repeated while
// holding the upload lock, and the data file is truncated back to the old
// committed offset if writing or metadata persistence fails.
func (s *store) appendTemp(id string, expectOffset int64, tmpPath string, size int64, checksum *checksumSpec, digest []byte, setLength *int64, now time.Time) (int64, error) {
	unlock := s.locks.acquire(id)
	defer unlock()

	m, err := s.load(id)
	if err != nil {
		return 0, err
	}
	if expired(m, now) {
		return m.Offset, errNotFound
	}
	if m.Concat == concatFinal || m.Frozen {
		return m.Offset, errImmutable
	}
	if expectOffset != m.Offset {
		return m.Offset, errOffsetConflict
	}
	if setLength != nil {
		if m.Length != nil {
			return m.Offset, errLengthLocked
		}
		if *setLength < m.Offset {
			return m.Offset, errLengthTooSmall
		}
	}
	limit := m.Length
	if setLength != nil {
		limit = setLength
	}
	if limit != nil {
		if m.Offset > *limit {
			return m.Offset, errLengthTooSmall
		}
		if size > *limit-m.Offset {
			return m.Offset, errTooLarge
		}
	}
	if checksum != nil && !checksum.matches(digest) {
		return m.Offset, errChecksumMismatch
	}
	if err := s.ensureDataLength(id, m); err != nil {
		return m.Offset, err
	}

	info, err := os.Stat(tmpPath)
	if err != nil {
		return m.Offset, fmt.Errorf("stat staged payload: %w", err)
	}
	if info.Size() != size {
		return m.Offset, fmt.Errorf("%w: staged payload size changed", errCorrupt)
	}

	oldOffset := m.Offset
	dataPath := s.dataPath(id)
	committed := false
	defer func() {
		if !committed {
			_ = truncateSync(dataPath, oldOffset)
		}
	}()

	dst, err := os.OpenFile(dataPath, os.O_WRONLY|os.O_APPEND, 0o600)
	if err != nil {
		return m.Offset, err
	}
	src, err := os.Open(tmpPath)
	if err != nil {
		_ = dst.Close()
		return m.Offset, err
	}
	written, copyErr := io.Copy(dst, src)
	_ = src.Close()
	if copyErr != nil {
		_ = dst.Close()
		return m.Offset, copyErr
	}
	if written != size {
		_ = dst.Close()
		return m.Offset, fmt.Errorf("%w: staged payload was short", errCorrupt)
	}
	if err := dst.Sync(); err != nil {
		_ = dst.Close()
		return m.Offset, err
	}
	if err := dst.Close(); err != nil {
		return m.Offset, err
	}

	m.Offset = oldOffset + size
	if setLength != nil {
		length := *setLength
		m.Length = &length
	}
	if err := s.save(id, m); err != nil {
		return oldOffset, err
	}
	committed = true
	return m.Offset, nil
}

func (s *store) createFinal(partIDs, partURLs []string, metadata string, now time.Time, expires *time.Time) (*uploadMeta, error) {
	unlock := s.locks.acquire(partIDs...)
	defer unlock()

	parts := make([]*uploadMeta, 0, len(partIDs))
	var total int64
	seen := make(map[string]bool, len(partIDs))
	for _, id := range partIDs {
		m, err := s.load(id)
		if err != nil {
			if errors.Is(err, errNotFound) {
				return nil, fmt.Errorf("%w: %s not found", errInvalidPart, id)
			}
			return nil, err
		}
		if expired(m, now) {
			return nil, fmt.Errorf("%w: %s has expired", errInvalidPart, id)
		}
		if m.Concat != concatPartial {
			return nil, fmt.Errorf("%w: %s is not a partial upload", errInvalidPart, id)
		}
		if m.Frozen {
			return nil, fmt.Errorf("%w: %s", errPartInUse, id)
		}
		if m.Length == nil || m.Offset != *m.Length {
			return nil, fmt.Errorf("%w: %s is not complete", errInvalidPart, id)
		}
		info, err := os.Stat(s.dataPath(id))
		if err != nil || info.Size() != *m.Length {
			return nil, fmt.Errorf("%w: %s data is not complete", errInvalidPart, id)
		}
		if *m.Length > 0 && total > (1<<63-1)-*m.Length {
			return nil, fmt.Errorf("%w: concatenated length overflows", errInvalidPart)
		}
		total += *m.Length
		if !seen[id] {
			parts = append(parts, m)
			seen[id] = true
		}
	}

	originals := make(map[string]*uploadMeta, len(parts))
	for _, m := range parts {
		originals[m.ID] = m.clone()
		m.Frozen = true
		if expires != nil && (m.Expires == nil || m.Expires.Before(*expires)) {
			e := *expires
			m.Expires = &e
		}
		if err := s.save(m.ID, m); err != nil {
			s.rollbackFrozen(originals)
			return nil, err
		}
	}

	var finalID string
	for attempt := 0; attempt < 8; attempt++ {
		id, err := newUploadID()
		if err != nil {
			s.rollbackFrozen(originals)
			return nil, err
		}
		finalID = id
		finalLength := total
		final := &uploadMeta{
			ID:       finalID,
			Length:   &finalLength,
			Offset:   total,
			Metadata: metadata,
			Concat:   concatFinal,
			Parts:    append([]string(nil), partIDs...),
			PartURLs: append([]string(nil), partURLs...),
			Created:  now,
			Expires:  expires,
		}
		err = s.create(final)
		if err == nil {
			return final, nil
		}
		if !errors.Is(err, os.ErrExist) {
			s.rollbackFrozen(originals)
			return nil, err
		}
	}
	s.rollbackFrozen(originals)
	return nil, errors.New("could not allocate final upload id")
}

func (s *store) rollbackFrozen(originals map[string]*uploadMeta) {
	for id, m := range originals {
		_ = s.save(id, m)
	}
}
