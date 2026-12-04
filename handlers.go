package tus

import (
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path"
	"strconv"
	"strings"
	"time"
)

func (s *Server) handlePost(w http.ResponseWriter, r *http.Request) {
	metadataValue, hasMetadata, err := singleHeader(r.Header, headerUploadMetadata)
	if err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	if hasMetadata {
		if _, err := validateMetadata(metadataValue); err != nil {
			s.writeError(w, http.StatusBadRequest, err.Error())
			return
		}
	}

	concat, err := parseConcat(r.Header)
	if err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	}

	length, hasLength, err := parseIntegerHeader(r.Header, headerUploadLength)
	if err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	hasDefer, err := parseDeferLength(r.Header)
	if err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	if hasLength && hasDefer {
		s.writeError(w, http.StatusBadRequest, "Upload-Length and Upload-Defer-Length are mutually exclusive")
		return
	}

	if concat != nil && concat.kind == concatFinal {
		if hasLength || hasDefer {
			s.writeError(w, http.StatusBadRequest, "final concatenation must not declare a length")
			return
		}
		if hasRequestBody(r) {
			s.writeError(w, http.StatusBadRequest, "final concatenation must not include a request body")
			return
		}
		s.handleCreateFinal(w, r, concat, metadataValue)
		return
	}

	if !hasLength && !hasDefer {
		s.writeError(w, http.StatusBadRequest, "Upload-Length or Upload-Defer-Length is required")
		return
	}
	if hasLength && s.cfg.MaxUploadSize > 0 && length > s.cfg.MaxUploadSize {
		s.writeError(w, http.StatusRequestEntityTooLarge, "Upload-Length exceeds server maximum")
		return
	}

	var checksum *checksumSpec
	if value, ok, err := singleHeader(r.Header, headerUploadChecksum); err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	} else if ok {
		checksum, err = parseChecksum(value)
		if err != nil {
			s.writeError(w, http.StatusBadRequest, err.Error())
			return
		}
	}

	bodyPresent := hasRequestBody(r)
	if bodyPresent && !hasOffsetContentType(r.Header) {
		s.writeError(w, http.StatusUnsupportedMediaType, "creation with upload requires Content-Type application/offset+octet-stream")
		return
	}

	var limit int64
	if hasLength {
		limit = length
	}
	if !hasLength && s.cfg.MaxUploadSize > 0 {
		limit = s.cfg.MaxUploadSize
	}

	if bodyPresent && limit > 0 && r.ContentLength > limit {
		s.writeError(w, http.StatusRequestEntityTooLarge, "payload exceeds Upload-Length")
		return
	}

	id, err := newUploadID()
	if err != nil {
		s.writeError(w, http.StatusInternalServerError, "could not allocate upload id")
		return
	}
	meta := &uploadMeta{
		ID:       id,
		Offset:   0,
		Metadata: metadataValue,
		Created:  s.now(),
		Expires:  s.expirationTime(),
	}
	if concat != nil {
		meta.Concat = concat.kind
	}
	if hasLength {
		lengthCopy := length
		meta.Length = &lengthCopy
	}
	if err := s.store.create(meta); err != nil {
		s.writeError(w, http.StatusInternalServerError, "could not create upload")
		return
	}

	newOffset := int64(0)
	if bodyPresent {
		result, err := s.receiveIntoUpload(r, id, 0, limit, checksum, nil)
		if err != nil {
			_ = s.store.remove(id)
			s.writeAppendError(w, err, result)
			return
		}
		newOffset = result
	}

	w.Header().Set("Location", s.resourceURL(id))
	w.Header().Set(headerUploadOffset, strconv.FormatInt(newOffset, 10))
	s.setExpirationHeader(w, meta.Expires)
	w.WriteHeader(http.StatusCreated)
}

func (s *Server) handleCreateFinal(w http.ResponseWriter, r *http.Request, concat *concatSpec, metadata string) {
	partIDs := make([]string, 0, len(concat.urls))
	for _, rawURL := range concat.urls {
		id, err := concatenationID(rawURL)
		if err != nil {
			s.writeError(w, http.StatusBadRequest, err.Error())
			return
		}
		partIDs = append(partIDs, id)
	}

	final, err := s.store.createFinal(partIDs, concat.urls, metadata, s.now(), s.expirationTime())
	if err != nil {
		switch {
		case errors.Is(err, errPartInUse):
			s.writeError(w, http.StatusConflict, err.Error())
		default:
			s.writeError(w, http.StatusBadRequest, err.Error())
		}
		return
	}

	w.Header().Set("Location", s.resourceURL(final.ID))
	w.Header().Set(headerUploadOffset, strconv.FormatInt(final.Offset, 10))
	w.Header().Set(headerUploadConcat, s.finalConcatHeader(final))
	s.setExpirationHeader(w, final.Expires)
	w.WriteHeader(http.StatusCreated)
}

func concatenationID(raw string) (string, error) {
	u, err := url.Parse(raw)
	if err != nil {
		return "", fmt.Errorf("invalid Upload-Concat URL %q: %w", raw, err)
	}
	if u.RawQuery != "" || u.Fragment != "" || u.Path == "" {
		return "", fmt.Errorf("invalid Upload-Concat URL %q", raw)
	}
	id := path.Base(path.Clean(u.Path))
	if !validID(id) {
		return "", fmt.Errorf("invalid upload id in Upload-Concat URL %q", raw)
	}
	return id, nil
}

func (s *Server) handlePatch(w http.ResponseWriter, r *http.Request) {
	id, ok := requestResourceID(r)
	if !ok {
		s.writeError(w, http.StatusNotFound, "upload not found")
		return
	}
	if !hasOffsetContentType(r.Header) {
		s.writeError(w, http.StatusUnsupportedMediaType, "PATCH requires Content-Type application/offset+octet-stream")
		return
	}
	offset, hasOffset, err := parseIntegerHeader(r.Header, headerUploadOffset)
	if err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	if !hasOffset {
		s.writeError(w, http.StatusBadRequest, "Upload-Offset is required")
		return
	}
	setLength, hasLength, err := parseIntegerHeader(r.Header, headerUploadLength)
	if err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	var lengthPtr *int64
	if hasLength {
		lengthPtr = &setLength
	}
	var checksum *checksumSpec
	if value, ok, err := singleHeader(r.Header, headerUploadChecksum); err != nil {
		s.writeError(w, http.StatusBadRequest, err.Error())
		return
	} else if ok {
		checksum, err = parseChecksum(value)
		if err != nil {
			s.writeError(w, http.StatusBadRequest, err.Error())
			return
		}
	}

	m, err := s.lookup(id)
	if err != nil {
		s.writeError(w, http.StatusNotFound, "upload not found")
		return
	}
	if m.Concat == concatFinal || m.Frozen {
		s.writeError(w, http.StatusForbidden, "upload is immutable")
		return
	}
	if hasLength {
		if m.Length != nil {
			s.writeError(w, http.StatusBadRequest, "Upload-Length is already set")
			return
		}
		if setLength < m.Offset {
			s.writeError(w, http.StatusBadRequest, "Upload-Length is smaller than current Upload-Offset")
			return
		}
		if s.cfg.MaxUploadSize > 0 && setLength > s.cfg.MaxUploadSize {
			s.writeError(w, http.StatusRequestEntityTooLarge, "Upload-Length exceeds server maximum")
			return
		}
	}
	limit := int64(0)
	if hasLength {
		limit = setLength
	} else if m.Length != nil {
		limit = *m.Length
	}
	if s.cfg.MaxUploadSize > 0 && limit == 0 {
		limit = s.cfg.MaxUploadSize
	}
	if limit > 0 && r.ContentLength > limit-m.Offset {
		s.writeError(w, http.StatusRequestEntityTooLarge, "payload exceeds Upload-Length")
		return
	}

	result, err := s.receiveIntoUpload(r, id, offset, limit, checksum, lengthPtr)
	if err != nil {
		s.writeAppendError(w, err, result)
		return
	}
	w.Header().Set(headerUploadOffset, strconv.FormatInt(result, 10))
	if m.Expires != nil {
		s.setExpirationHeader(w, m.Expires)
	}
	w.WriteHeader(http.StatusNoContent)
}

func (s *Server) receiveIntoUpload(r *http.Request, id string, expectOffset, limit int64, checksum *checksumSpec, newLength *int64) (int64, error) {
	tmpPath, size, digest, err := s.spool(r.Body, id, limit, checksum)
	if err != nil {
		return expectOffset, err
	}
	defer os.Remove(tmpPath)
	if r.ContentLength > 0 && size != r.ContentLength {
		return expectOffset, errPayloadLength
	}

	return s.store.appendTemp(id, expectOffset, tmpPath, size, checksum, digest, newLength, s.now())
}

func (s *Server) spool(body io.Reader, id string, limit int64, checksum *checksumSpec) (string, int64, []byte, error) {
	if body == nil {
		body = http.NoBody
	}
	dir := s.store.dir(id)
	file, err := os.CreateTemp(dir, ".payload-*")
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return "", 0, nil, errNotFound
		}
		return "", 0, nil, err
	}
	path := file.Name()
	ok := false
	defer func() {
		_ = file.Close()
		if !ok {
			_ = os.Remove(path)
		}
	}()

	var writer io.Writer = file
	var hasher hashWriter
	if checksum != nil {
		hasher = checksum.newHash()
		writer = io.MultiWriter(file, hasher)
	}
	var n int64
	reader := body
	if limit > 0 {
		reader = io.LimitReader(body, limit+1)
	}
	n, err = io.Copy(writer, reader)
	if err != nil {
		return "", 0, nil, err
	}
	if limit > 0 && n > limit {
		return "", 0, nil, errTooLarge
	}
	if err := file.Sync(); err != nil {
		return "", 0, nil, err
	}
	if err := file.Close(); err != nil {
		return "", 0, nil, err
	}
	var digest []byte
	if hasher != nil {
		digest = hasher.Sum(nil)
	}
	ok = true
	return path, n, digest, nil
}

func (s *Server) writeAppendError(w http.ResponseWriter, err error, currentOffset int64) {
	switch {
	case errors.Is(err, errNotFound):
		s.writeError(w, http.StatusNotFound, "upload not found")
	case errors.Is(err, errOffsetConflict):
		w.Header().Set(headerUploadOffset, strconv.FormatInt(currentOffset, 10))
		s.writeError(w, http.StatusConflict, "Upload-Offset does not match the current offset")
	case errors.Is(err, errChecksumMismatch):
		w.Header().Set(headerUploadOffset, strconv.FormatInt(currentOffset, 10))
		s.writeError(w, StatusChecksumMismatch, "upload checksum mismatch")
	case errors.Is(err, errTooLarge):
		s.writeError(w, http.StatusRequestEntityTooLarge, "payload exceeds Upload-Length")
	case errors.Is(err, errImmutable):
		s.writeError(w, http.StatusForbidden, "upload is immutable")
	case errors.Is(err, errLengthLocked):
		s.writeError(w, http.StatusBadRequest, "Upload-Length is already set")
	case errors.Is(err, errLengthTooSmall):
		s.writeError(w, http.StatusBadRequest, "Upload-Length is smaller than current Upload-Offset")
	case errors.Is(err, errCorrupt):
		s.writeError(w, http.StatusInternalServerError, "upload storage is inconsistent")
	case errors.Is(err, errPayloadLength):
		s.writeError(w, http.StatusBadRequest, "request payload length does not match Content-Length")
	default:
		s.writeError(w, http.StatusInternalServerError, "upload storage failure")
	}
}

func (s *Server) lookup(id string) (*uploadMeta, error) {
	m, err := s.store.load(id)
	if err != nil {
		return nil, err
	}
	if expired(m, s.now()) {
		return nil, errNotFound
	}
	return m, nil
}

func (s *Server) handleHead(w http.ResponseWriter, r *http.Request) {
	id, ok := requestResourceID(r)
	if !ok {
		s.writeError(w, http.StatusNotFound, "upload not found")
		return
	}
	m, err := s.lookup(id)
	if err != nil {
		s.writeError(w, http.StatusNotFound, "upload not found")
		return
	}
	s.setMetaHeaders(w, m)
	w.WriteHeader(http.StatusOK)
}

func (s *Server) setMetaHeaders(w http.ResponseWriter, m *uploadMeta) {
	w.Header().Set(headerUploadOffset, strconv.FormatInt(m.Offset, 10))
	if m.Length != nil {
		w.Header().Set(headerUploadLength, strconv.FormatInt(*m.Length, 10))
	} else {
		w.Header().Set(headerUploadDeferLength, "1")
	}
	if m.Metadata != "" {
		w.Header().Set(headerUploadMetadata, m.Metadata)
	}
	switch m.Concat {
	case concatPartial:
		w.Header().Set(headerUploadConcat, concatPartial)
	case concatFinal:
		w.Header().Set(headerUploadConcat, s.finalConcatHeader(m))
	}
	s.setExpirationHeader(w, m.Expires)
}

func (s *Server) finalConcatHeader(m *uploadMeta) string {
	urls := m.PartURLs
	if len(urls) != len(m.Parts) {
		urls = make([]string, 0, len(m.Parts))
		for _, id := range m.Parts {
			urls = append(urls, s.resourceURL(id))
		}
	}
	return concatFinal + "; " + strings.Join(urls, " ")
}

func (s *Server) setExpirationHeader(w http.ResponseWriter, expires *time.Time) {
	if expires != nil {
		w.Header().Set(headerUploadExpires, expires.UTC().Format(http.TimeFormat))
	}
}

func (s *Server) handleGet(w http.ResponseWriter, r *http.Request) {
	id, ok := requestResourceID(r)
	if !ok {
		s.writeError(w, http.StatusNotFound, "upload not found")
		return
	}
	m, err := s.lookup(id)
	if err != nil {
		s.writeError(w, http.StatusNotFound, "upload not found")
		return
	}
	if m.Concat == concatPartial {
		s.writeError(w, http.StatusForbidden, "partial uploads cannot be read as complete files")
		return
	}
	if m.Length == nil || m.Offset != *m.Length {
		s.writeError(w, http.StatusForbidden, "upload is not complete")
		return
	}

	var files []*os.File
	defer func() {
		for _, f := range files {
			_ = f.Close()
		}
	}()
	if m.Concat == concatFinal {
		for _, partID := range m.Parts {
			part, err := s.lookup(partID)
			if err != nil || part.Length == nil || part.Offset != *part.Length {
				s.writeError(w, http.StatusInternalServerError, "concatenation part is unavailable")
				return
			}
			f, err := os.Open(s.store.dataPath(partID))
			if err != nil {
				s.writeError(w, http.StatusInternalServerError, "could not open upload data")
				return
			}
			files = append(files, f)
			info, err := f.Stat()
			if err != nil || info.Size() != *part.Length {
				s.writeError(w, http.StatusInternalServerError, "upload data is inconsistent")
				return
			}
		}
	} else {
		f, err := os.Open(s.store.dataPath(id))
		if err != nil {
			s.writeError(w, http.StatusInternalServerError, "could not open upload data")
			return
		}
		files = append(files, f)
		info, err := f.Stat()
		if err != nil || info.Size() != m.Offset {
			s.writeError(w, http.StatusInternalServerError, "upload data is inconsistent")
			return
		}
	}

	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Length", strconv.FormatInt(m.Offset, 10))
	w.WriteHeader(http.StatusOK)
	for _, f := range files {
		if _, err := io.Copy(w, f); err != nil {
			return
		}
	}
}

func (s *Server) handleDelete(w http.ResponseWriter, r *http.Request) {
	id, ok := requestResourceID(r)
	if !ok {
		s.writeError(w, http.StatusNotFound, "upload not found")
		return
	}
	if err := s.deleteUpload(id); err != nil {
		if errors.Is(err, errImmutable) {
			s.writeError(w, http.StatusForbidden, "upload is referenced by a final concatenation")
			return
		}
		if errors.Is(err, errNotFound) {
			s.writeError(w, http.StatusNotFound, "upload not found")
			return
		}
		s.writeError(w, http.StatusInternalServerError, "could not delete upload")
		return
	}
	w.WriteHeader(http.StatusNoContent)
}

func (s *Server) deleteUpload(id string) error {
	initial, err := s.store.load(id)
	if err != nil {
		return err
	}

	if initial.Concat == concatFinal {
		ids := append([]string{id}, initial.Parts...)
		unlock := s.store.locks.acquire(ids...)
		defer unlock()

		m, err := s.store.load(id)
		if err != nil {
			if errors.Is(err, errNotFound) {
				return nil
			}
			return err
		}
		if m.Concat != concatFinal {
			return errNotFound
		}
		if err := s.store.remove(id); err != nil {
			return err
		}
		for _, partID := range m.Parts {
			if !validID(partID) {
				continue
			}
			if err := s.store.remove(partID); err != nil {
				return err
			}
		}
		return nil
	}

	unlock := s.store.locks.acquire(id)
	defer unlock()
	m, err := s.store.load(id)
	if err != nil {
		if errors.Is(err, errNotFound) {
			return nil
		}
		return err
	}
	if m.Frozen {
		return errImmutable
	}
	return s.store.remove(id)
}

type hashWriter interface {
	io.Writer
	Sum([]byte) []byte
}
