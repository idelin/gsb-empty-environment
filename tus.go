// Package tus implements an embeddable server for the tus 1.0 resumable
// upload protocol using only the Go standard library.
//
// The server exposes an http.Handler and coordinates a small, crash-aware
// filesystem store. Protocol validation is performed before any mutation and
// payloads are staged and checksummed before they are appended to an upload.
package tus

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"net/http"
	"os"
	"path"
	"strings"
	"sync"
	"time"
)

// Version is the only tus protocol version supported by this package.
const Version = "1.0.0"

// StatusChecksumMismatch is the tus checksum extension status code returned
// when an Upload-Checksum header does not match the request payload.
const StatusChecksumMismatch = 460

// Config controls a Server.
type Config struct {
	// Root is the directory used to persist upload metadata and data. If it is
	// empty, a temporary directory is created and removed by Close.
	Root string

	// BasePath is the URL path prefix used in Location headers and in URLs
	// emitted by the concatenation extension. It defaults to "/uploads".
	BasePath string

	// UploadExpiration enables the expiration extension. A zero value disables
	// expiration and background reclamation.
	UploadExpiration time.Duration

	// SweepInterval is how often expired uploads are reclaimed. When zero, a
	// value derived from UploadExpiration is used.
	SweepInterval time.Duration

	// MaxUploadSize is an optional upper bound for uploads, including
	// deferred-length uploads. A zero value means no package-level limit.
	MaxUploadSize int64

	// Now is replaceable for deterministic tests. It defaults to time.Now.
	Now func() time.Time
}

// Server is an embeddable tus 1.0 endpoint.
type Server struct {
	cfg     Config
	store   *store
	stop    chan struct{}
	done    chan struct{}
	ownRoot bool

	closeOnce sync.Once
	closeErr  error
}

// NewServer creates a tus server rooted at cfg.Root.
func NewServer(cfg Config) (*Server, error) {
	cfg = normalizeConfig(cfg)

	ownRoot := false
	if cfg.Root == "" {
		dir, err := os.MkdirTemp("", "tus-store-*")
		if err != nil {
			return nil, fmt.Errorf("create temporary upload root: %w", err)
		}
		cfg.Root = dir
		ownRoot = true
	}
	if err := os.MkdirAll(cfg.Root, 0o700); err != nil {
		if ownRoot {
			_ = os.RemoveAll(cfg.Root)
		}
		return nil, fmt.Errorf("create upload root: %w", err)
	}

	s := &Server{
		cfg:     cfg,
		store:   newStore(cfg.Root),
		ownRoot: ownRoot,
	}
	if cfg.UploadExpiration > 0 {
		s.stop = make(chan struct{})
		s.done = make(chan struct{})
		go s.janitor()
	}
	return s, nil
}

func normalizeConfig(cfg Config) Config {
	if cfg.BasePath == "" {
		cfg.BasePath = "/uploads"
	}
	if !strings.HasPrefix(cfg.BasePath, "/") {
		cfg.BasePath = "/" + cfg.BasePath
	}
	cfg.BasePath = strings.TrimRight(cfg.BasePath, "/")
	if cfg.Now == nil {
		cfg.Now = time.Now
	}
	if cfg.MaxUploadSize < 0 {
		cfg.MaxUploadSize = 0
	}
	if cfg.SweepInterval <= 0 && cfg.UploadExpiration > 0 {
		interval := cfg.UploadExpiration / 4
		if interval < 50*time.Millisecond {
			interval = 50 * time.Millisecond
		}
		if interval > time.Minute {
			interval = time.Minute
		}
		cfg.SweepInterval = interval
	}
	return cfg
}

// Handler returns the server as an http.Handler.
func (s *Server) Handler() http.Handler {
	return s
}

// Close stops background reclamation and, if the server created a temporary
// root, removes it.
func (s *Server) Close() error {
	s.closeOnce.Do(func() {
		if s.stop != nil {
			close(s.stop)
			<-s.done
		}
		if s.ownRoot {
			s.closeErr = os.RemoveAll(s.cfg.Root)
		}
	})
	return s.closeErr
}

func (s *Server) now() time.Time {
	return s.cfg.Now()
}

func (s *Server) expirationTime() *time.Time {
	if s.cfg.UploadExpiration <= 0 {
		return nil
	}
	t := s.now().Add(s.cfg.UploadExpiration)
	return &t
}

func (s *Server) resourceURL(id string) string {
	base := s.cfg.BasePath
	if base == "" {
		return "/" + id
	}
	return strings.TrimRight(base, "/") + "/" + id
}

func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	w.Header().Set(headerTusResumable, Version)
	w.Header().Set("Cache-Control", "no-store")

	if r.Method == http.MethodOptions {
		s.handleOptions(w, r)
		return
	}
	if err := requireTusVersion(r); err != nil {
		s.writeError(w, http.StatusPreconditionFailed, err.Error())
		return
	}

	switch r.Method {
	case http.MethodPost:
		s.handlePost(w, r)
	case http.MethodPatch:
		s.handlePatch(w, r)
	case http.MethodHead:
		s.handleHead(w, r)
	case http.MethodGet:
		s.handleGet(w, r)
	case http.MethodDelete:
		s.handleDelete(w, r)
	default:
		w.Header().Set("Allow", "OPTIONS, POST, PATCH, HEAD, GET, DELETE")
		s.writeError(w, http.StatusMethodNotAllowed, "method not allowed")
	}
}

func (s *Server) handleOptions(w http.ResponseWriter, r *http.Request) {
	w.Header().Set("Tus-Version", Version)
	w.Header().Set("Tus-Extension",
		"creation,creation-with-upload,creation-defer-length,checksum,concatenation,termination,expiration")
	w.Header().Set("Tus-Checksum-Algorithm", "md5,sha1,sha256")
	if s.cfg.MaxUploadSize > 0 {
		w.Header().Set("Tus-Max-Size", fmt.Sprintf("%d", s.cfg.MaxUploadSize))
	}
	w.WriteHeader(http.StatusNoContent)
}

func (s *Server) writeError(w http.ResponseWriter, status int, message string) {
	w.WriteHeader(status)
	if message != "" {
		_, _ = fmt.Fprintln(w, message)
	}
}

func requestResourceID(r *http.Request) (string, bool) {
	cleaned := path.Clean(r.URL.Path)
	id := path.Base(cleaned)
	if id == "." || id == "/" || !validID(id) {
		return "", false
	}
	return id, true
}

func validID(id string) bool {
	if len(id) != 32 {
		return false
	}
	for i := 0; i < len(id); i++ {
		c := id[i]
		if (c < '0' || c > '9') && (c < 'a' || c > 'f') {
			return false
		}
	}
	return true
}

func newUploadID() (string, error) {
	var b [16]byte
	if _, err := rand.Read(b[:]); err != nil {
		return "", err
	}
	return hex.EncodeToString(b[:]), nil
}

func (s *Server) janitor() {
	defer close(s.done)
	ticker := time.NewTicker(s.cfg.SweepInterval)
	defer ticker.Stop()
	for {
		select {
		case <-s.stop:
			return
		case <-ticker.C:
			_ = s.SweepExpired(context.Background())
		}
	}
}

// SweepExpired removes uploads whose expiration time has passed. Final
// concatenation objects remove all of their referenced partial uploads.
func (s *Server) SweepExpired(ctx context.Context) error {
	if s.cfg.UploadExpiration <= 0 {
		return nil
	}
	entries, err := os.ReadDir(s.cfg.Root)
	if err != nil {
		return err
	}
	var errs []error
	for _, entry := range entries {
		if err := ctx.Err(); err != nil {
			return err
		}
		if !entry.IsDir() || !validID(entry.Name()) {
			continue
		}
		if err := s.sweepOne(entry.Name()); err != nil {
			errs = append(errs, err)
		}
	}
	return errors.Join(errs...)
}

func (s *Server) sweepOne(id string) error {
	m, err := s.store.load(id)
	if err != nil {
		if errors.Is(err, errNotFound) {
			return nil
		}
		return err
	}
	if !expired(m, s.now()) {
		return nil
	}
	if m.Concat == concatFinal {
		return s.deleteUpload(id)
	}
	if m.Frozen {
		return nil
	}

	unlock := s.store.locks.acquire(id)
	defer unlock()
	m, err = s.store.load(id)
	if err != nil {
		if errors.Is(err, errNotFound) {
			return nil
		}
		return err
	}
	if !expired(m, s.now()) || m.Frozen || m.Concat == concatFinal {
		return nil
	}
	return s.store.remove(id)
}
