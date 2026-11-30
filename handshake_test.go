package tls13

import (
	"bytes"
	"crypto/sha256"
	"errors"
	"testing"
)

func newTestPair(t *testing.T) (*Handshake, *Handshake) {
	t.Helper()
	client, err := NewClientHandshake(TLS_AES_128_GCM_SHA256)
	if err != nil {
		t.Fatal(err)
	}
	server, err := NewServerHandshake(TLS_AES_128_GCM_SHA256)
	if err != nil {
		t.Fatal(err)
	}
	shared := bytes.Repeat([]byte{0x42}, 32)
	if err := client.SetSharedSecret(shared); err != nil {
		t.Fatal(err)
	}
	if err := server.SetSharedSecret(shared); err != nil {
		t.Fatal(err)
	}
	return client, server
}

func exchange(t *testing.T, from, to *Handshake, message []byte) {
	t.Helper()
	if err := from.WriteHandshake(message); err != nil {
		t.Fatalf("write %s: %v", HandshakeType(message[0]), err)
	}
	if err := to.ReadHandshake(message); err != nil {
		t.Fatalf("read %s: %v", HandshakeType(message[0]), err)
	}
}

func TestStandardOneRTTStateMachine(t *testing.T) {
	client, server := newTestPair(t)
	clientHello := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("client hello"))
	if err := client.WriteHandshake(clientHello); err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(clientHello); err != nil {
		t.Fatal(err)
	}

	serverHello := MarshalHandshakeMessage(HandshakeTypeServerHello, []byte("server hello"))
	exchange(t, server, client, serverHello)
	encryptedExtensions := MarshalHandshakeMessage(HandshakeTypeEncryptedExtensions, []byte("extensions"))
	exchange(t, server, client, encryptedExtensions)
	serverCertificate := MarshalHandshakeMessage(HandshakeTypeCertificate, []byte("certificate"))
	exchange(t, server, client, serverCertificate)
	serverCertificateVerify := MarshalHandshakeMessage(HandshakeTypeCertificateVerify, []byte("certificate verify"))
	exchange(t, server, client, serverCertificateVerify)

	serverFinished, err := server.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := client.ReadHandshake(serverFinished); err != nil {
		t.Fatal(err)
	}
	clientFinished, err := client.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(clientFinished); err != nil {
		t.Fatal(err)
	}

	if !client.Complete() || !server.Complete() {
		t.Fatalf("handshake not complete: client=%s server=%s", client.State(), server.State())
	}
	if !bytes.Equal(client.TranscriptHash(), server.TranscriptHash()) {
		t.Fatal("client/server transcript hash mismatch")
	}
	clientSecrets, err := client.ApplicationTrafficSecrets()
	if err != nil {
		t.Fatal(err)
	}
	serverSecrets, err := server.ApplicationTrafficSecrets()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(clientSecrets.Client, serverSecrets.Client) ||
		!bytes.Equal(clientSecrets.Server, serverSecrets.Server) {
		t.Fatal("application traffic secret mismatch")
	}
	clientResumption, err := client.ResumptionMasterSecret()
	if err != nil {
		t.Fatal(err)
	}
	serverResumption, err := server.ResumptionMasterSecret()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(clientResumption, serverResumption) {
		t.Fatal("resumption master secret mismatch")
	}
}

func TestHelloRetryRequestFlowAndTranscript(t *testing.T) {
	client, server := newTestPair(t)
	ch1 := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("client hello one"))
	if err := client.WriteHandshake(ch1); err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(ch1); err != nil {
		t.Fatal(err)
	}
	hrr := MarshalHandshakeMessage(HandshakeTypeHelloRetryRequest, []byte("retry"))
	exchange(t, server, client, hrr)
	if client.State() != StateHelloRetryReceived || server.State() != StateWaitClientHelloRetry {
		t.Fatalf("HRR states: client=%s server=%s", client.State(), server.State())
	}
	ch2 := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("client hello two"))
	exchange(t, client, server, ch2)

	sh := MarshalHandshakeMessage(HandshakeTypeServerHello, []byte("server hello"))
	exchange(t, server, client, sh)
	ee := MarshalHandshakeMessage(HandshakeTypeEncryptedExtensions, []byte("extensions"))
	exchange(t, server, client, ee)
	cert := MarshalHandshakeMessage(HandshakeTypeCertificate, []byte("certificate"))
	exchange(t, server, client, cert)
	cv := MarshalHandshakeMessage(HandshakeTypeCertificateVerify, []byte("certificate verify"))
	exchange(t, server, client, cv)

	serverFinished, err := server.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := client.ReadHandshake(serverFinished); err != nil {
		t.Fatal(err)
	}
	clientFinished, err := client.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(clientFinished); err != nil {
		t.Fatal(err)
	}
	if !client.Complete() || !server.Complete() {
		t.Fatal("HRR handshake not complete")
	}

	messageHash, err := MessageHash(TLS_AES_128_GCM_SHA256, ch1)
	if err != nil {
		t.Fatal(err)
	}
	h := sha256.New()
	for _, message := range [][]byte{messageHash, hrr, ch2, sh, ee, cert, cv, serverFinished, clientFinished} {
		_, _ = h.Write(message)
	}
	if !bytes.Equal(h.Sum(nil), client.TranscriptHash()) {
		t.Fatalf("HRR transcript mismatch\n got %x\nwant %x", client.TranscriptHash(), h.Sum(nil))
	}
}

func TestHandshakeRejectsBadOrderAndFinished(t *testing.T) {
	client, server := newTestPair(t)
	ch := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("ch"))
	if err := client.WriteHandshake(ch); err != nil {
		t.Fatal(err)
	}
	ee := MarshalHandshakeMessage(HandshakeTypeEncryptedExtensions, []byte("ee"))
	if err := client.ReadHandshake(ee); !errors.Is(err, ErrUnexpectedHandshake) {
		t.Fatalf("EE before SH: got %v", err)
	}
	if err := server.ReadHandshake(ch); err != nil {
		t.Fatal(err)
	}
	sh := MarshalHandshakeMessage(HandshakeTypeServerHello, []byte("sh"))
	exchange(t, server, client, sh)
	exchange(t, server, client, ee)

	// A server Finished with an invalid MAC must not enter the transcript.
	badFinished := MarshalHandshakeMessage(HandshakeTypeFinished, make([]byte, TLS_AES_128_GCM_SHA256.HashSize()))
	if err := client.ReadHandshake(badFinished); !errors.Is(err, ErrFinishedVerification) {
		t.Fatalf("bad Finished: got %v", err)
	}
	if err := server.WriteHandshake(MarshalHandshakeMessage(HandshakeTypeClientHello, nil)); !errors.Is(err, ErrUnexpectedHandshake) {
		t.Fatalf("server accepted ClientHello out of order: %v", err)
	}
}

func TestCompatibilityChangeCipherSpec(t *testing.T) {
	client, server := newTestPair(t)
	if err := client.HandleCompatibilityCCS(CompatibilityChangeCipherSpec()); err != nil {
		t.Fatalf("CCS during handshake: %v", err)
	}
	if err := client.HandleCompatibilityCCS([]byte{2}); err == nil {
		t.Fatal("invalid CCS value accepted")
	}

	ch := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("ch"))
	if err := client.WriteHandshake(ch); err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(ch); err != nil {
		t.Fatal(err)
	}
	sh := MarshalHandshakeMessage(HandshakeTypeServerHello, []byte("sh"))
	exchange(t, server, client, sh)
	ee := MarshalHandshakeMessage(HandshakeTypeEncryptedExtensions, []byte("ee"))
	exchange(t, server, client, ee)
	serverFinished, err := server.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := client.ReadHandshake(serverFinished); err != nil {
		t.Fatal(err)
	}
	clientFinished, err := client.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(clientFinished); err != nil {
		t.Fatal(err)
	}
	if err := server.HandleCompatibilityCCS(CompatibilityChangeCipherSpec()); !errors.Is(err, ErrChangeCipherSpec) {
		t.Fatalf("post-handshake CCS: got %v", err)
	}
}

func TestHandshakeRecordLayers(t *testing.T) {
	client, server := newTestPair(t)
	ch := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("ch"))
	if err := client.WriteHandshake(ch); err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(ch); err != nil {
		t.Fatal(err)
	}
	sh := MarshalHandshakeMessage(HandshakeTypeServerHello, []byte("sh"))
	exchange(t, server, client, sh)

	clientHandshakeLayer, err := client.HandshakeRecordLayer()
	if err != nil {
		t.Fatal(err)
	}
	serverHandshakeLayer, err := server.HandshakeRecordLayer()
	if err != nil {
		t.Fatal(err)
	}
	record, err := serverHandshakeLayer.Seal(ContentTypeHandshake, []byte("encrypted server flight"), 5)
	if err != nil {
		t.Fatal(err)
	}
	typ, got, err := clientHandshakeLayer.Open(record)
	if err != nil {
		t.Fatal(err)
	}
	if typ != ContentTypeHandshake || string(got) != "encrypted server flight" {
		t.Fatalf("handshake record = %s %q", typ, got)
	}
}

func TestHandshakeKeyUpdateIntegration(t *testing.T) {
	client, server := newTestPair(t)
	ch := MarshalHandshakeMessage(HandshakeTypeClientHello, []byte("ch"))
	if err := client.WriteHandshake(ch); err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(ch); err != nil {
		t.Fatal(err)
	}
	sh := MarshalHandshakeMessage(HandshakeTypeServerHello, []byte("sh"))
	exchange(t, server, client, sh)
	ee := MarshalHandshakeMessage(HandshakeTypeEncryptedExtensions, []byte("ee"))
	exchange(t, server, client, ee)
	serverFinished, err := server.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := client.ReadHandshake(serverFinished); err != nil {
		t.Fatal(err)
	}
	clientFinished, err := client.BuildFinished()
	if err != nil {
		t.Fatal(err)
	}
	if err := server.ReadHandshake(clientFinished); err != nil {
		t.Fatal(err)
	}

	clientLayer, err := client.ApplicationRecordLayer()
	if err != nil {
		t.Fatal(err)
	}
	serverLayer, err := server.ApplicationRecordLayer()
	if err != nil {
		t.Fatal(err)
	}
	record, err := clientLayer.Seal(ContentTypeApplicationData, []byte("before key update"), 0)
	if err != nil {
		t.Fatal(err)
	}
	if _, got, err := serverLayer.Open(record); err != nil || string(got) != "before key update" {
		t.Fatalf("application data before update: %q %v", got, err)
	}

	update, err := clientLayer.SendKeyUpdate(UpdateRequested)
	if err != nil {
		t.Fatal(err)
	}
	_, updateMessage, err := serverLayer.Open(update)
	if err != nil {
		t.Fatal(err)
	}
	response, err := serverLayer.HandleKeyUpdate(updateMessage)
	if err != nil {
		t.Fatal(err)
	}
	_, responseMessage, err := clientLayer.Open(response)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := clientLayer.HandleKeyUpdate(responseMessage); err != nil {
		t.Fatal(err)
	}

	record, err = serverLayer.Seal(ContentTypeApplicationData, []byte("after key update"), 4)
	if err != nil {
		t.Fatal(err)
	}
	if _, got, err := clientLayer.Open(record); err != nil || string(got) != "after key update" {
		t.Fatalf("application data after update: %q %v", got, err)
	}
}
