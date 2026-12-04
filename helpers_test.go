package tus

import (
	"bytes"
	"crypto/md5"
	"crypto/sha1"
	"crypto/sha256"
	"encoding/base64"
	"io"
	"net/http"
	"net/http/httptest"
	"testing"
)

type testEnv struct {
	t       *testing.T
	server  *Server
	baseURL string
	root    string
}

func newTestEnv(t *testing.T, cfg Config) *testEnv {
	t.Helper()
	if cfg.Root == "" {
		cfg.Root = t.TempDir()
	}
	if cfg.BasePath == "" {
		cfg.BasePath = "/uploads"
	}
	srv, err := NewServer(cfg)
	if err != nil {
		t.Fatalf("NewServer: %v", err)
	}
	t.Cleanup(func() {
		_ = srv.Close()
	})
	return &testEnv{t: t, server: srv, baseURL: "http://tus.test", root: cfg.Root}
}

func (e *testEnv) request(method, target string, headers map[string]string, body []byte) *http.Response {
	e.t.Helper()
	requestHeaders := make(map[string]string, len(headers)+1)
	requestHeaders[headerTusResumable] = Version
	for key, value := range headers {
		requestHeaders[key] = value
	}
	return e.rawRequest(method, target, requestHeaders, body)
}

func (e *testEnv) rawRequest(method, target string, headers map[string]string, body []byte) *http.Response {
	e.t.Helper()
	var reader io.Reader
	if body != nil {
		reader = bytes.NewReader(body)
	}
	req := httptest.NewRequest(method, e.baseURL+target, reader)
	for key, value := range headers {
		req.Header.Set(key, value)
	}
	recorder := httptest.NewRecorder()
	e.server.ServeHTTP(recorder, req)
	return recorder.Result()
}

func (e *testEnv) create(headers map[string]string, body []byte) (*http.Response, string) {
	e.t.Helper()
	resp := e.request(http.MethodPost, "/uploads", headers, body)
	return resp, resp.Header.Get("Location")
}

func (e *testEnv) patch(location string, headers map[string]string, body []byte) *http.Response {
	e.t.Helper()
	requestHeaders := make(map[string]string, len(headers)+1)
	for key, value := range headers {
		requestHeaders[key] = value
	}
	if _, ok := requestHeaders["Content-Type"]; !ok {
		requestHeaders["Content-Type"] = contentTypeOffset
	}
	return e.request(http.MethodPatch, location, requestHeaders, body)
}

func (e *testEnv) head(location string) *http.Response {
	e.t.Helper()
	return e.request(http.MethodHead, location, nil, nil)
}

func readBody(t *testing.T, resp *http.Response) string {
	t.Helper()
	defer resp.Body.Close()
	data, err := io.ReadAll(resp.Body)
	if err != nil {
		t.Fatalf("read body: %v", err)
	}
	return string(data)
}

func checksumHeader(algorithm string, payload []byte) string {
	var digest []byte
	switch algorithm {
	case "md5":
		sum := md5.Sum(payload)
		digest = sum[:]
	case "sha1":
		sum := sha1.Sum(payload)
		digest = sum[:]
	default:
		sum := sha256.Sum256(payload)
		digest = sum[:]
	}
	return algorithm + " " + base64.StdEncoding.EncodeToString(digest)
}
