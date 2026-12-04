package tus

import (
	"fmt"
	"net/http"
	"testing"
)

func TestConcatenation(t *testing.T) {
	env := newTestEnv(t, Config{})

	createPartial := func(data string) string {
		t.Helper()
		resp, location := env.create(map[string]string{
			headerUploadLength: fmt.Sprintf("%d", len(data)),
			headerUploadConcat: concatPartial,
		}, nil)
		readBody(t, resp)
		if resp.StatusCode != http.StatusCreated {
			t.Fatalf("partial create status = %d", resp.StatusCode)
		}
		resp = env.patch(location, map[string]string{headerUploadOffset: "0"}, []byte(data))
		readBody(t, resp)
		if resp.StatusCode != http.StatusNoContent {
			t.Fatalf("partial upload status = %d", resp.StatusCode)
		}
		head := env.head(location)
		_ = readBody(t, head)
		if got := head.Header.Get(headerUploadConcat); got != concatPartial {
			t.Fatalf("partial Upload-Concat = %q", got)
		}
		return location
	}

	first := createPartial("first-")
	second := createPartial("second")

	resp := env.request(http.MethodGet, first, nil, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("GET partial status = %d", resp.StatusCode)
	}

	urlFirst := env.baseURL + first
	urlSecond := env.baseURL + second
	resp, finalLocation := env.create(map[string]string{
		headerUploadConcat: "final; " + urlFirst + " " + urlSecond,
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("final create status = %d", resp.StatusCode)
	}
	if got := resp.Header.Get(headerUploadOffset); got != "12" {
		t.Fatalf("final creation offset = %q", got)
	}

	head := env.head(finalLocation)
	_ = readBody(t, head)
	wantConcat := "final; " + urlFirst + " " + urlSecond
	if got := head.Header.Get(headerUploadConcat); got != wantConcat {
		t.Fatalf("final Upload-Concat = %q, want %q", got, wantConcat)
	}
	if got := head.Header.Get(headerUploadLength); got != "12" {
		t.Fatalf("final Upload-Length = %q", got)
	}
	if got := head.Header.Get(headerUploadOffset); got != "12" {
		t.Fatalf("final Upload-Offset = %q", got)
	}

	resp = env.request(http.MethodGet, finalLocation, nil, nil)
	if got := readBody(t, resp); got != "first-second" {
		t.Fatalf("final GET body = %q", got)
	}

	resp = env.patch(finalLocation, map[string]string{headerUploadOffset: "12"}, []byte("x"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("PATCH final status = %d", resp.StatusCode)
	}
	resp = env.patch(first, map[string]string{headerUploadOffset: "6"}, []byte("x"))
	readBody(t, resp)
	if resp.StatusCode != http.StatusForbidden {
		t.Fatalf("PATCH frozen partial status = %d", resp.StatusCode)
	}

	resp, incomplete := env.create(map[string]string{
		headerUploadLength: "3",
		headerUploadConcat: concatPartial,
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("incomplete partial create status = %d", resp.StatusCode)
	}
	resp, _ = env.create(map[string]string{
		headerUploadConcat: "final; " + env.baseURL + incomplete,
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("final from incomplete part status = %d", resp.StatusCode)
	}

	resp, normal := env.create(map[string]string{headerUploadLength: "0"}, nil)
	readBody(t, resp)
	resp, _ = env.create(map[string]string{
		headerUploadConcat: "final; " + env.baseURL + normal,
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("final from normal upload status = %d", resp.StatusCode)
	}

	resp, _ = env.create(map[string]string{
		headerUploadConcat: "final; /uploads/0123456789abcdef0123456789abcdef",
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("final with missing part status = %d", resp.StatusCode)
	}

	resp, _ = env.create(map[string]string{headerUploadConcat: "final", headerUploadLength: "0"}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusBadRequest {
		t.Fatalf("malformed final header status = %d", resp.StatusCode)
	}
}

func TestFinalDeleteCascades(t *testing.T) {
	env := newTestEnv(t, Config{})
	resp, first := env.create(map[string]string{
		headerUploadLength: "1",
		headerUploadConcat: concatPartial,
	}, nil)
	readBody(t, resp)
	resp = env.patch(first, map[string]string{headerUploadOffset: "0"}, []byte("a"))
	readBody(t, resp)

	resp, final := env.create(map[string]string{
		headerUploadConcat: "final; " + env.baseURL + first,
	}, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusCreated {
		t.Fatalf("final create status = %d", resp.StatusCode)
	}
	resp = env.request(http.MethodDelete, final, nil, nil)
	readBody(t, resp)
	if resp.StatusCode != http.StatusNoContent {
		t.Fatalf("DELETE final status = %d", resp.StatusCode)
	}
	for _, target := range []string{final, first} {
		head := env.head(target)
		_ = readBody(t, head)
		if head.StatusCode != http.StatusNotFound {
			t.Fatalf("HEAD %s after cascade status = %d", target, head.StatusCode)
		}
	}
}
