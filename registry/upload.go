package registry

import (
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"hash"
	"sync"
	"time"
)

// UploadStatus is the lifecycle state of an upload session.
type UploadStatus string

const (
	// UploadActive sessions can still receive bytes.
	UploadActive UploadStatus = "active"
	// UploadCompleted sessions have produced a content-addressed blob.
	UploadCompleted UploadStatus = "completed"
	// UploadAborted sessions have been discarded.
	UploadAborted UploadStatus = "aborted"
)

// UploadSession is an in-memory chunked upload state machine.
type UploadSession struct {
	ID         string
	Repository string

	mu          sync.Mutex
	status      UploadStatus
	createdAt   time.Time
	updatedAt   time.Time
	completedAt time.Time
	size        int64
	buffer      []byte
	hasher      hash.Hash
	digest      Digest
}

// UploadInfo is a concurrency-safe snapshot of an upload session.
type UploadInfo struct {
	ID          string
	Repository  string
	Status      UploadStatus
	Size        int64
	Digest      Digest
	CreatedAt   time.Time
	UpdatedAt   time.Time
	CompletedAt time.Time
}

// BeginUpload creates an active upload session in a repository.
func (r *Registry) BeginUpload(ctx context.Context, repository string) (*UploadSession, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if err := ValidateRepositoryName(repository); err != nil {
		return nil, err
	}

	id, err := newUploadID()
	if err != nil {
		return nil, err
	}
	now := r.currentTime()
	session := &UploadSession{
		ID:         id,
		Repository: repository,
		status:     UploadActive,
		createdAt:  now,
		updatedAt:  now,
		hasher:     sha256.New(),
	}

	r.mu.Lock()
	r.ensureRepositoryLocked(repository)
	r.uploads[id] = session
	r.rev++
	r.mu.Unlock()
	return session, nil
}

// Write appends one chunk to the session and updates its SHA-256 hasher.
func (s *UploadSession) Write(chunk []byte) (int, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.status != UploadActive {
		return 0, ErrUploadClosed
	}
	if len(chunk) == 0 {
		return 0, nil
	}
	s.buffer = append(s.buffer, chunk...)
	if _, err := s.hasher.Write(chunk); err != nil {
		return 0, err
	}
	s.size += int64(len(chunk))
	s.updatedAt = time.Now()
	return len(chunk), nil
}

// WriteUpload writes a chunk through the registry session map.
func (r *Registry) WriteUpload(sessionID string, chunk []byte) (int, error) {
	session, ok := r.getUploadSession(sessionID)
	if !ok {
		return 0, fmt.Errorf("%w: %s", ErrUploadNotFound, sessionID)
	}
	return session.Write(chunk)
}

// CompleteUpload verifies the accumulated bytes against expected (when set),
// stores the blob, and adds a repository reference. The completed blob receives
// the configured grace window even if no tag has been bound yet.
func (r *Registry) CompleteUpload(ctx context.Context, sessionID string, expected Digest) (Digest, error) {
	if err := ctx.Err(); err != nil {
		return "", err
	}
	if expected != "" {
		if err := expected.Validate(); err != nil {
			return "", err
		}
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	session, exists := r.uploads[sessionID]
	if !exists {
		return "", fmt.Errorf("%w: %s", ErrUploadNotFound, sessionID)
	}

	session.mu.Lock()
	defer session.mu.Unlock()
	if session.status != UploadActive {
		return "", fmt.Errorf("%w: %s", ErrUploadClosed, sessionID)
	}

	sum := session.hasher.Sum(nil)
	digest := Digest(SHA256Algorithm + ":" + hex.EncodeToString(sum))
	if expected != "" && expected != digest {
		return "", fmt.Errorf("%w: session %s expected %s computed %s", ErrDigestMismatch, sessionID, expected, digest)
	}

	data := append([]byte(nil), session.buffer...)
	now := r.currentTime()
	object, exists := r.objects[digest]
	if exists {
		if object.Kind != ObjectBlob {
			return "", fmt.Errorf("%w: digest %s is already stored as %s", ErrInvalidManifest, digest, object.Kind)
		}
	} else {
		r.objects[digest] = &Object{
			Digest:     digest,
			MediaType:  MediaTypeOctetStream,
			Kind:       ObjectBlob,
			Size:       session.size,
			Data:       data,
			CreatedAt:  now,
			GraceUntil: now.Add(r.grace),
		}
	}
	repository := r.ensureRepositoryLocked(session.Repository)
	repository.Blobs[digest] = struct{}{}

	session.status = UploadCompleted
	session.digest = digest
	session.completedAt = now
	session.updatedAt = now
	session.buffer = nil
	r.rev++
	return digest, nil
}

// AbortUpload marks an active session aborted and removes it from the active
// session index. Any staged bytes are discarded with the session.
func (r *Registry) AbortUpload(sessionID string) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	session, exists := r.uploads[sessionID]
	if !exists {
		return fmt.Errorf("%w: %s", ErrUploadNotFound, sessionID)
	}
	session.mu.Lock()
	defer session.mu.Unlock()
	if session.status != UploadActive {
		return fmt.Errorf("%w: %s", ErrUploadClosed, sessionID)
	}
	session.status = UploadAborted
	session.updatedAt = r.currentTime()
	session.buffer = nil
	delete(r.uploads, sessionID)
	r.rev++
	return nil
}

// GetUpload returns a session snapshot.
func (r *Registry) GetUpload(sessionID string) (UploadInfo, bool) {
	session, ok := r.getUploadSession(sessionID)
	if !ok {
		return UploadInfo{}, false
	}
	return session.Info(), true
}

// Info returns a locked snapshot of the session.
func (s *UploadSession) Info() UploadInfo {
	s.mu.Lock()
	defer s.mu.Unlock()
	return UploadInfo{
		ID:          s.ID,
		Repository:  s.Repository,
		Status:      s.status,
		Size:        s.size,
		Digest:      s.digest,
		CreatedAt:   s.createdAt,
		UpdatedAt:   s.updatedAt,
		CompletedAt: s.completedAt,
	}
}

func (r *Registry) getUploadSession(sessionID string) (*UploadSession, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	session, exists := r.uploads[sessionID]
	return session, exists
}

func newUploadID() (string, error) {
	var raw [16]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return "", err
	}
	return hex.EncodeToString(raw[:]), nil
}
