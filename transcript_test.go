package tls13

import (
	"crypto/sha256"
	"errors"
	"testing"
)

func TestHelloRetryRequestTranscriptFolding(t *testing.T) {
	tr, err := NewTranscriptHash(TLS_AES_128_GCM_SHA256)
	if err != nil {
		t.Fatal(err)
	}
	clientHello1 := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("client hello 1"))
	hrr := MarshalHandshakeMessage(HandshakeTypeHelloRetryRequest, []byte("retry"))
	clientHello2 := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("client hello 2"))

	if err := tr.AddHandshakeMessage(clientHello1); err != nil {
		t.Fatal(err)
	}
	if err := tr.AddHandshakeMessage(hrr); err != nil {
		t.Fatal(err)
	}
	if !tr.HelloRetryRequestSeen() {
		t.Fatal("HelloRetryRequestSeen = false")
	}
	if err := tr.AddHandshakeMessage(clientHello2); err != nil {
		t.Fatal(err)
	}

	wantMessageHash, err := MessageHash(TLS_AES_128_GCM_SHA256, clientHello1)
	if err != nil {
		t.Fatal(err)
	}
	h := sha256.New()
	_, _ = h.Write(wantMessageHash)
	_, _ = h.Write(hrr)
	_, _ = h.Write(clientHello2)
	want := h.Sum(nil)
	if string(tr.Hash()) != string(want) {
		t.Fatalf("folded transcript mismatch\n got %x\nwant %x", tr.Hash(), want)
	}
	if string(tr.ClientHello1Hash()) != string(sha256Sum(clientHello1)) {
		t.Fatalf("ClientHello1Hash mismatch")
	}

	if err := tr.AddHandshakeMessage(hrr); !errors.Is(err, ErrUnexpectedHandshake) {
		t.Fatalf("second HRR: got %v, want ErrUnexpectedHandshake", err)
	}
}

func TestExplicitFoldRequiresSingleClientHello(t *testing.T) {
	tr, err := NewTranscriptHash(TLS_AES_128_GCM_SHA256)
	if err != nil {
		t.Fatal(err)
	}
	if err := tr.FoldClientHello1(); !errors.Is(err, ErrUnexpectedHandshake) {
		t.Fatalf("empty transcript fold: got %v", err)
	}
	ch := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("ch"))
	sh := MarshalHandshakeMessage(HandshakeTypeServerHello, []byte("sh"))
	if err := tr.Add(ch); err != nil {
		t.Fatal(err)
	}
	if err := tr.Add(sh); err != nil {
		t.Fatal(err)
	}
	if err := tr.FoldClientHello1(); !errors.Is(err, ErrUnexpectedHandshake) {
		t.Fatalf("late fold: got %v", err)
	}
}

func sha256Sum(b []byte) []byte {
	sum := sha256.Sum256(b)
	return sum[:]
}

func TestHandshakeBufferReassembly(t *testing.T) {
	first := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("hello"))
	second := MarshalHandshakeMessage(HandshakeTypeFinished, make([]byte, 32))
	stream := append(append([]byte{}, first...), second...)

	var buf HandshakeBuffer
	got, err := buf.Feed(stream[:3])
	if err != nil || len(got) != 0 {
		t.Fatalf("partial feed: %v %d", err, len(got))
	}
	got, err = buf.Feed(stream[3:])
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 2 || string(got[0]) != string(first) || string(got[1]) != string(second) {
		t.Fatalf("reassembled messages mismatch")
	}
}
