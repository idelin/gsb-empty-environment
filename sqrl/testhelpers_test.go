package sqrl

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
	"time"
)

// testKey is a simulated SQRL identity Ed25519 key pair.
type testKey struct {
	pub  ed25519.PublicKey
	priv ed25519.PrivateKey
}

func mustKey(t *testing.T) *testKey {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatalf("generate ed25519 key: %v", err)
	}
	return &testKey{pub: pub, priv: priv}
}

func sqrl64(b []byte) string { return base64.RawURLEncoding.EncodeToString(b) }

func keyTokenOf(k ed25519.PublicKey) string { return sqrl64(k) }

// fakeClock is a controllable time source for expiry tests.
type fakeClock struct {
	t time.Time
}

func newFakeClock() *fakeClock {
	return &fakeClock{t: time.Date(2026, 6, 1, 12, 0, 0, 0, time.UTC)}
}

func (c *fakeClock) now() time.Time { return c.t }

func (c *fakeClock) advance(d time.Duration) { c.t = c.t.Add(d) }

// tx is a client transaction under construction.
type tx struct {
	client string
	server string
	ids    string
	pids   string
	urs    string
}

// mintTx asks the engine for a fresh nut and returns a transaction seeded with
// the initial server echo string.
func mintTx(t *testing.T, e *Engine, clientIP string) *tx {
	t.Helper()
	challenge, err := e.MintChallenge(clientIP)
	if err != nil {
		t.Fatalf("MintChallenge: %v", err)
	}
	return &tx{server: challenge.Server}
}

// setClient encodes the CRLF name=value client transaction block.
func (x *tx) setClient(t *testing.T, fields ...[2]string) {
	t.Helper()
	var block strings.Builder
	for i, field := range fields {
		if i > 0 {
			block.WriteString("\r\n")
		}
		block.WriteString(field[0])
		block.WriteByte('=')
		block.WriteString(field[1])
	}
	x.client = sqrl64([]byte(block.String()))
}

func (x *tx) signIDS(k *testKey) {
	x.ids = sqrl64(ed25519.Sign(k.priv, SigningBytes(x.client, x.server)))
}

func (x *tx) signPIDS(k *testKey) {
	x.pids = sqrl64(ed25519.Sign(k.priv, SigningBytes(x.client, x.server)))
}

func (x *tx) signURS(k *testKey) {
	x.urs = sqrl64(ed25519.Sign(k.priv, SigningBytes(x.client, x.server)))
}

func (x *tx) unsignedIDS() { x.ids = "" }

func (x *tx) request(clientIP string) Request {
	return Request{
		Client:   x.client,
		Server:   x.server,
		IDS:      x.ids,
		PIDS:     x.pids,
		URS:      x.urs,
		ClientIP: clientIP,
	}
}

func (x *tx) process(t *testing.T, e *Engine, clientIP string) (*Outcome, error) {
	t.Helper()
	return e.Process(x.request(clientIP))
}

// commandFields builds the standard ver/cmd/idk prefix.
func commandFields(k *testKey, cmd Command, extra ...[2]string) [][2]string {
	fields := [][2]string{
		{"ver", "1"},
		{"cmd", string(cmd)},
		{"idk", keyTokenOf(k.pub)},
	}
	return append(fields, extra...)
}

// newSignedCmdTx mints a nut, builds and ids-signs a command transaction.
func newSignedCmdTx(t *testing.T, e *Engine, clientIP string, k *testKey, cmd Command, extra ...[2]string) *tx {
	t.Helper()
	x := mintTx(t, e, clientIP)
	x.setClient(t, commandFields(k, cmd, extra...)...)
	x.signIDS(k)
	return x
}

func mustOutcome(t *testing.T, out *Outcome, err error) *Outcome {
	t.Helper()
	if err != nil {
		t.Fatalf("Process returned unexpected error: %v", err)
	}
	if out == nil {
		t.Fatal("Process returned nil outcome")
	}
	return out
}

func wantSentinel(t *testing.T, err error, target error) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected error wrapping %v, got nil", target)
	}
	if !errors.Is(err, target) {
		t.Fatalf("expected error wrapping %v, got %v", target, err)
	}
}

func wantRejectTIF(t *testing.T, err error, want TIF) *RejectError {
	t.Helper()
	var rejected *RejectError
	if !errors.As(err, &rejected) {
		t.Fatalf("expected *RejectError, got %T: %v", err, err)
	}
	if rejected.TIF != want {
		t.Fatalf("reject TIF = %s (0x%04X), want %s (0x%04X)", rejected.TIF, uint16(rejected.TIF), want, uint16(want))
	}
	return rejected
}

func assertTIF(t *testing.T, got, want TIF) {
	t.Helper()
	if got != want {
		t.Fatalf("TIF = 0x%04X %v, want 0x%04X %v", uint16(got), got.Names(), uint16(want), want.Names())
	}
}

// mutateB64 flips one character at the middle of a Base64url string to a
// different alphabet character while preserving length.
func mutateB64(s string) string {
	alphabet := "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
	idx := len(s) / 2
	orig := s[idx]
	repl := alphabet[0]
	for _, c := range alphabet {
		if byte(c) != byte(orig) {
			repl = byte(c)
			break
		}
	}
	return s[:idx] + string(repl) + s[idx+1:]
}

func serveForm(t *testing.T, handler http.Handler, target string, form url.Values, remoteAddr string) *httptest.ResponseRecorder {
	t.Helper()
	var body io.Reader
	if form != nil {
		body = strings.NewReader(form.Encode())
	}
	req := httptest.NewRequest(http.MethodPost, target, body)
	if form != nil {
		req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	}
	if remoteAddr != "" {
		req.RemoteAddr = remoteAddr
	}
	recorder := httptest.NewRecorder()
	handler.ServeHTTP(recorder, req)
	return recorder
}

func parseFormBody(t *testing.T, body string) url.Values {
	t.Helper()
	values, err := url.ParseQuery(body)
	if err != nil {
		t.Fatalf("parse response form: %v", err)
	}
	return values
}

func newRecorder() *httptest.ResponseRecorder { return httptest.NewRecorder() }

func httptestNewRequestGet(target string) *http.Request {
	return httptest.NewRequest(http.MethodGet, target, nil)
}

func httptestNewRequestPostForm(target string, form url.Values) *http.Request {
	req := httptest.NewRequest(http.MethodPost, target, strings.NewReader(form.Encode()))
	req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	return req
}

func newRecorderRequestPost(target string, body io.Reader) *http.Request {
	return httptest.NewRequest(http.MethodPost, target, body)
}

const testIP = "203.0.113.42"
const testIPOther = "198.51.100.7"
