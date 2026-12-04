package tus

import (
	"net/http"
	"net/http/httptest"
	"testing"
)

func TestOptionsAndVersionValidation(t *testing.T) {
	env := newTestEnv(t, Config{})

	resp := env.request(http.MethodOptions, "/uploads", nil, nil)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("OPTIONS status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get("Tus-Version"); got != Version {
		t.Fatalf("Tus-Version = %q", got)
	}

	resp = env.rawRequest(http.MethodPost, "/uploads", map[string]string{headerUploadLength: "0"}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusPreconditionFailed {
		t.Fatalf("missing Tus-Resumable status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get(headerTusResumable); got != Version {
		t.Fatalf("error response Tus-Resumable = %q", got)
	}

	resp = env.request(http.MethodPost, "/uploads", map[string]string{
		headerTusResumable: "0.9.0",
		headerUploadLength: "0",
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusPreconditionFailed {
		t.Fatalf("wrong Tus-Resumable status = %d", resp.StatusCode)
	}
}

func TestCreationHeaderValidation(t *testing.T) {
	env := newTestEnv(t, Config{})

	tests := []struct {
		name    string
		headers map[string]string
		status  int
	}{
		{
			name:    "both length and defer",
			headers: map[string]string{headerUploadLength: "4", headerUploadDeferLength: "1"},
			status:  http.StatusBadRequest,
		},
		{
			name:    "bad defer value",
			headers: map[string]string{headerUploadDeferLength: "2"},
			status:  http.StatusBadRequest,
		},
		{
			name:    "bad length",
			headers: map[string]string{headerUploadLength: "-1"},
			status:  http.StatusBadRequest,
		},
		{
			name:    "invalid metadata base64",
			headers: map[string]string{headerUploadLength: "0", headerUploadMetadata: "filename @@"},
			status:  http.StatusBadRequest,
		},
		{
			name:    "invalid metadata key",
			headers: map[string]string{headerUploadLength: "0", headerUploadMetadata: "bad key dGVzdA=="},
			status:  http.StatusBadRequest,
		},
		{
			name:    "unsupported checksum",
			headers: map[string]string{headerUploadLength: "3", headerUploadChecksum: "crc32 AAAA"},
			status:  http.StatusBadRequest,
		},
		{
			name:    "malformed checksum",
			headers: map[string]string{headerUploadLength: "3", headerUploadChecksum: "sha256"},
			status:  http.StatusBadRequest,
		},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			resp, _ := env.create(tc.headers, nil)
			readBody(t, resp)
			if resp.StatusCode != tc.status {
				t.Fatalf("status = %d, want %d", resp.StatusCode, tc.status)
			}
		})
	}

	resp, location := env.create(map[string]string{
		headerUploadLength:   "0",
		headerUploadMetadata: "filename dGVzdC50eHQ=,is_confidential",
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("valid metadata status = %d", resp.StatusCode)
	}
	head := env.head(location)
	_ = readBody(t, head)
	if got := head.Header.Get(headerUploadMetadata); got != "filename dGVzdC50eHQ=,is_confidential" {
		t.Fatalf("Upload-Metadata = %q", got)
	}
}

func TestDuplicateSingletonHeadersRejected(t *testing.T) {
	env := newTestEnv(t, Config{})
	req := httptest.NewRequest(http.MethodPost, env.baseURL+"/uploads", nil)
	req.Header.Set(headerTusResumable, Version)
	req.Header.Add(headerUploadLength, "1")
	req.Header.Add(headerUploadLength, "2")
	recorder := httptest.NewRecorder()
	env.server.ServeHTTP(recorder, req)
	resp := recorder.Result()
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("duplicate Upload-Length status = %d", resp.StatusCode)
	}
}

func TestOffsetAndMethodConflicts(t *testing.T) {
	env := newTestEnv(t, Config{})
	resp, location := env.create(map[string]string{headerUploadLength: "10"}, nil)
	readBody(t, resp)

	resp = env.patch(location, map[string]string{headerUploadOffset: "1"}, []byte("x"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusConflict {
		t.Fatalf("offset conflict status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get(headerUploadOffset); got != "0" {
		t.Fatalf("conflict offset = %q", got)
	}

	resp = env.rawRequest(http.MethodPatch, location, map[string]string{
		headerTusResumable: Version,
		headerUploadOffset: "0",
	}, []byte("x"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusUnsupportedMediaType {
		t.Fatalf("missing PATCH Content-Type status = %d", resp.StatusCode)
	}

	resp = env.rawRequest(http.MethodPatch, location, map[string]string{
		headerTusResumable: Version,
		"Content-Type":     contentTypeOffset,
	}, []byte("x"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("missing Upload-Offset status = %d", resp.StatusCode)
	}

	resp = env.request(http.MethodPut, location, map[string]string{"Content-Type": "text/plain"}, []byte("x"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusMethodNotAllowed {
		t.Fatalf("PUT status = %d", resp.StatusCode)
	}
}
