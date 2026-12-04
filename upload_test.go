package tus

import (
	"context"
	"io"
	"net/http"
	"os"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestDeferredLength(t *testing.T) {
	env := newTestEnv(t, Config{})

	resp, location := env.create(map[string]string{headerUploadDeferLength: "1"}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("deferred create status = %d", resp.StatusCode)
	}

	head := env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadDeferLength); got != "1" {
		t.Fatalf("Upload-Defer-Length = %q", got)
	}
	if got := head.Header.Get(headerUploadLength); got != "" {
		t.Fatalf("unexpected Upload-Length = %q", got)
	}

	resp = env.patch(location, map[string]string{headerUploadOffset: "0"}, []byte("abc"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("first deferred PATCH status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get(headerUploadOffset); got != "3" {
		t.Fatalf("offset after PATCH = %q", got)
	}

	resp = env.patch(location, map[string]string{
		headerUploadOffset: "3",
		headerUploadLength: "2",
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("length smaller than offset status = %d", resp.StatusCode)
	}

	resp = env.patch(location, map[string]string{
		headerUploadOffset:   "3",
		headerUploadLength:   "10",
		headerUploadChecksum: checksumHeader("sha256", []byte("bad")),
	}, []byte("def"))
	readBody(t, resp)
	if resp.StatusCode != StatusChecksumMismatch {
		t.Fatalf("deferred length with bad checksum status = %d", resp.StatusCode)
	}
	head = env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadDeferLength); got != "1" {
		t.Fatalf("failed checksum must not declare a length, got defer %q", got)
	}
	if got := head.Header.Get(headerUploadOffset); got != "3" {
		t.Fatalf("failed checksum changed offset to %q", got)
	}

	resp = env.patch(location, map[string]string{
		headerUploadOffset: "3",
		headerUploadLength: "10",
	}, []byte("def"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("set deferred length status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get(headerUploadOffset); got != "6" {
		t.Fatalf("offset after length declaration = %q", got)
	}

	resp = env.patch(location, map[string]string{
		headerUploadOffset: "6",
		headerUploadLength: "20",
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("immutable length status = %d", resp.StatusCode)
	}

	resp = env.patch(location, map[string]string{headerUploadOffset: "6"}, []byte("ghij"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("finish deferred upload status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get(headerUploadOffset); got != "10" {
		t.Fatalf("final offset = %q", got)
	}

	resp = env.patch(location, map[string]string{headerUploadOffset: "10"}, []byte("x"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusRequestEntityTooLarge {
		t.Fatalf("overflow status = %d", resp.StatusCode)
	}
	head = env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadOffset); got != "10" {
		t.Fatalf("offset polluted after overflow: %q", got)
	}
	if got := head.Header.Get(headerUploadLength); got != "10" {
		t.Fatalf("Upload-Length = %q", got)
	}

	resp = env.request(http.MethodGet, location, nil, nil)
	if got := readBody(t, resp); got != "abcdefghij" {
		t.Fatalf("GET body = %q", got)
	}
}

func TestConcurrentPatchConflict(t *testing.T) {
	env := newTestEnv(t, Config{})
	resp, location := env.create(map[string]string{headerUploadLength: "10"}, nil)
	readBody(t, resp)

	var ready sync.WaitGroup
	ready.Add(2)
	start := make(chan struct{})
	type result struct {
		status int
		offset string
	}
	results := make(chan result, 2)
	for _, payload := range []string{"aaaaa", "bbbbb"} {
		payload := payload
		go func() {
			ready.Done()
			<-start
			r := env.patch(location, map[string]string{headerUploadOffset: "0"}, []byte(payload))
			defer r.Body.Close()
			results <- result{status: r.StatusCode, offset: r.Header.Get(headerUploadOffset)}
		}()
	}
	ready.Wait()
	close(start)
	a, b := <-results, <-results

	successes := 0
	conflicts := 0
	for _, r := range []result{a, b} {
		switch r.status {
		case http.StatusNoContent:
			successes++
		case http.StatusConflict:
			conflicts++
			if r.offset != "5" {
				t.Fatalf("conflict Upload-Offset = %q, want 5", r.offset)
			}
		}
	}
	if successes != 1 || conflicts != 1 {
		t.Fatalf("concurrent results = %+v, want one 204 and one 409", []result{a, b})
	}

	head := env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadOffset); got != "5" {
		t.Fatalf("offset after concurrent PATCH = %q", got)
	}
}

func TestChecksumMismatchRollsBack(t *testing.T) {
	env := newTestEnv(t, Config{})
	resp, location := env.create(map[string]string{headerUploadLength: "20"}, nil)
	readBody(t, resp)

	resp = env.patch(location, map[string]string{
		headerUploadOffset:   "0",
		headerUploadChecksum: checksumHeader("sha256", []byte("other")),
	}, []byte("hello"))
	readBody(t, resp)
	if resp.StatusCode != StatusChecksumMismatch {
		t.Fatalf("checksum mismatch status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get(headerUploadOffset); got != "0" {
		t.Fatalf("checksum mismatch offset = %q", got)
	}
	head := env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadOffset); got != "0" {
		t.Fatalf("offset polluted by failed checksum: %q", got)
	}

	resp = env.patch(location, map[string]string{
		headerUploadOffset:   "0",
		headerUploadChecksum: checksumHeader("sha1", []byte("hello")),
	}, []byte("hello"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("correct checksum status = %d", resp.StatusCode)
	}

	resp = env.patch(location, map[string]string{
		headerUploadOffset:   "5",
		headerUploadChecksum: checksumHeader("md5", []byte("world")),
	}, []byte("world"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("md5 checksum status = %d", resp.StatusCode)
	}

	// The failed chunk must not have been written before the successful ones.
	head = env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadOffset); got != "10" {
		t.Fatalf("offset after checksummed writes = %q", got)
	}
	resp = env.patch(location, map[string]string{headerUploadOffset: "10"}, []byte("0123456789"))
	readBody(t, resp)
	resp = env.request(http.MethodGet, location, nil, nil)
	if got := readBody(t, resp); got != "hello"+"world"+"0123456789" {
		t.Fatalf("GET body = %q", got)
	}
}

func TestCreationWithUpload(t *testing.T) {
	env := newTestEnv(t, Config{})
	payload := []byte("hello")
	resp, location := env.create(map[string]string{
		headerUploadLength:   "5",
		"Content-Type":       contentTypeOffset,
		headerUploadChecksum: checksumHeader("sha256", payload),
	}, payload)
	readBody(t, resp)
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("creation-with-upload status = %d", resp.StatusCode)
	}
	if location == "" {
		t.Fatal("missing Location")
	}
	if got := resp.Header.Get(headerUploadOffset); got != "5" {
		t.Fatalf("creation-with-upload offset = %q", got)
	}
	head := env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadOffset); got != "5" {
		t.Fatalf("HEAD offset = %q", got)
	}
	resp = env.request(http.MethodGet, location, nil, nil)
	if got := readBody(t, resp); got != string(payload) {
		t.Fatalf("GET body = %q", got)
	}

	resp, location = env.create(map[string]string{
		headerUploadLength:   "5",
		"Content-Type":       contentTypeOffset,
		headerUploadChecksum: checksumHeader("sha256", []byte("bad")),
	}, payload)
	readBody(t, resp)
	if resp.StatusCode != StatusChecksumMismatch {
		t.Fatalf("creation checksum mismatch status = %d", resp.StatusCode)
	}
	if location != "" {
		t.Fatalf("mismatched creation must not expose a Location, got %q", location)
	}
}

func TestCreationWithUploadRequiresOffsetContentType(t *testing.T) {
	env := newTestEnv(t, Config{})
	for _, contentType := range []string{"", "text/plain"} {
		headers := map[string]string{headerUploadLength: "3"}
		if contentType != "" {
			headers["Content-Type"] = contentType
		}
		resp, location := env.create(headers, []byte("abc"))
		readBody(t, resp)
		if resp.StatusCode != http.StatusUnsupportedMediaType {
			t.Fatalf("Content-Type %q status = %d", contentType, resp.StatusCode)
		}
		if location != "" {
			t.Fatalf("invalid creation exposed Location %q", location)
		}
	}

	resp, location := env.create(map[string]string{
		headerUploadLength: "3",
		"Content-Type":     contentTypeOffset,
	}, []byte("abc"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusCreated || location == "" {
		t.Fatalf("valid creation status = %d, location = %q", resp.StatusCode, location)
	}
}

func TestRandomizedSequentialAppends(t *testing.T) {
	env := newTestEnv(t, Config{})
	payload := make([]byte, 128)
	for i := range payload {
		payload[i] = byte(i)
	}
	resp, location := env.create(map[string]string{headerUploadLength: "128"}, nil)
	readBody(t, resp)

	var offset int64
	for offset < int64(len(payload)) {
		chunkSize := int64(7)
		if remaining := int64(len(payload)) - offset; chunkSize > remaining {
			chunkSize = remaining
		}
		chunk := payload[offset : offset+chunkSize]
		resp = env.patch(location, map[string]string{
			headerUploadOffset:   itoa(offset),
			headerUploadChecksum: checksumHeader("sha256", chunk),
		}, chunk)
		readBody(t, resp)
		if resp.StatusCode != http.StatusNoContent {
			t.Fatalf("chunk at %d status = %d", offset, resp.StatusCode)
		}
		offset += chunkSize
	}
	resp = env.request(http.MethodGet, location, nil, nil)
	body, err := io.ReadAll(resp.Body)
	resp.Body.Close()
	if err != nil {
		t.Fatal(err)
	}
	if string(body) != string(payload) {
		t.Fatal("uploaded content does not match")
	}
}

func TestUncommittedTrailingDataIsRolledBack(t *testing.T) {
	env := newTestEnv(t, Config{})
	resp, location := env.create(map[string]string{headerUploadLength: "10"}, nil)
	readBody(t, resp)
	id := strings.TrimPrefix(location, "/uploads/")

	// Simulate a crash after data was appended but before metadata was
	// committed. The next append must truncate back to the committed offset.
	file, err := os.OpenFile(env.server.store.dataPath(id), os.O_WRONLY|os.O_APPEND, 0o600)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := file.WriteString("uncommitted-garbage"); err != nil {
		t.Fatal(err)
	}
	if err := file.Sync(); err != nil {
		t.Fatal(err)
	}
	if err := file.Close(); err != nil {
		t.Fatal(err)
	}

	head := env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadOffset); got != "0" {
		t.Fatalf("HEAD exposed uncommitted offset %q", got)
	}

	resp = env.patch(location, map[string]string{headerUploadOffset: "0"}, []byte("hello"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("first repair PATCH status = %d", resp.StatusCode)
	}
	resp = env.patch(location, map[string]string{headerUploadOffset: "5"}, []byte("world"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("second repair PATCH status = %d", resp.StatusCode)
	}
	resp = env.request(http.MethodGet, location, nil, nil)
	if got := readBody(t, resp); got != "helloworld" {
		t.Fatalf("trailing bytes leaked into upload: %q", got)
	}
}

func TestMaxUploadSize(t *testing.T) {
	env := newTestEnv(t, Config{MaxUploadSize: 4})
	resp, _ := env.create(map[string]string{headerUploadLength: "5"}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusRequestEntityTooLarge {
		t.Fatalf("oversized declared length status = %d", resp.StatusCode)
	}

	resp, location := env.create(map[string]string{headerUploadDeferLength: "1"}, nil)
	readBody(t, resp)
	resp = env.patch(location, map[string]string{
		headerUploadOffset: "0",
		headerUploadLength: "5",
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusRequestEntityTooLarge {
		t.Fatalf("deferred Upload-Length over maximum status = %d", resp.StatusCode)
	}
	head := env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadDeferLength); got != "1" {
		t.Fatalf("oversized deferred length was stored: %q", got)
	}

	resp = env.patch(location, map[string]string{headerUploadOffset: "0"}, []byte("12345"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusRequestEntityTooLarge {
		t.Fatalf("oversized deferred payload status = %d", resp.StatusCode)
	}
	head = env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadOffset); got != "0" {
		t.Fatalf("offset polluted by oversized payload: %q", got)
	}
}

func TestDeleteAndExpiration(t *testing.T) {
	env := newTestEnv(t, Config{})
	resp, location := env.create(map[string]string{headerUploadLength: "3"}, nil)
	readBody(t, resp)

	resp = env.request(http.MethodDelete, location, nil, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("DELETE status = %d", resp.StatusCode)
	}
	head := env.head(location)
	readBody(t, head)
	if head.StatusCode != http.StatusNotFound {
		t.Fatalf("HEAD after DELETE status = %d", head.StatusCode)
	}
	resp = env.patch(location, map[string]string{headerUploadOffset: "0"}, []byte("abc"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusNotFound {
		t.Fatalf("PATCH after DELETE status = %d", resp.StatusCode)
	}

	var (
		clockMu sync.Mutex
		clock   = time.Unix(1_000_000, 0).UTC()
	)
	expiredEnv := newTestEnv(t, Config{
		UploadExpiration: time.Minute,
		SweepInterval:    time.Hour,
		Now: func() time.Time {
			clockMu.Lock()
			defer clockMu.Unlock()
			return clock
		},
	})
	resp, expiredLocation := expiredEnv.create(map[string]string{headerUploadLength: "4"}, nil)
	readBody(t, resp)
	id := strings.TrimPrefix(expiredLocation, "/uploads/")
	head = expiredEnv.head(expiredLocation)
	readBody(t, head)
	if got := head.Header.Get(headerUploadExpires); got == "" {
		t.Fatal("missing Upload-Expires")
	}

	clockMu.Lock()
	clock = clock.Add(2 * time.Minute)
	clockMu.Unlock()
	if err := expiredEnv.server.SweepExpired(context.Background()); err != nil {
		t.Fatalf("SweepExpired: %v", err)
	}
	head = expiredEnv.head(expiredLocation)
	readBody(t, head)
	if head.StatusCode != http.StatusNotFound {
		t.Fatalf("HEAD expired upload status = %d", head.StatusCode)
	}
	if _, err := os.Stat(expiredEnv.server.store.dir(id)); !os.IsNotExist(err) {
		t.Fatalf("expired upload directory still exists: %v", err)
	}
}

func itoa(n int64) string {
	return strconv.FormatInt(n, 10)
}
