package tls13

import (
	"bytes"
	"encoding/binary"
	"errors"
	"math"
	"testing"
)

func testDirectionalKeys(t *testing.T) *DirectionalKeys {
	t.Helper()
	secret := mustHex(t,
		"b3eddb126e067f35a780b3abf45e2d8f3b1a950738f52e9600746a0e27a55a21")
	d, err := NewDirectionalKeys(TLS_AES_128_GCM_SHA256, secret)
	if err != nil {
		t.Fatal(err)
	}
	return d
}

func TestRecordPaddingAndNonce(t *testing.T) {
	sender := testDirectionalKeys(t)
	receiver := testDirectionalKeys(t)
	assertHex(t, "nonce seq 0", NonceForSequence(sender.IV(), 0), "5bd3c71b836e0b76bb73265f")
	assertHex(t, "nonce seq 1", NonceForSequence(sender.IV(), 1), "5bd3c71b836e0b76bb73265e")
	max := uint64(0x0102030405060708)
	assertHex(t, "nonce max", NonceForSequence(sender.IV(), max), "5bd3c71b826c0872be752157")

	content := []byte("application payload ending in zero\x00")
	record, err := sender.Seal(ContentTypeApplicationData, content, 23)
	if err != nil {
		t.Fatal(err)
	}
	if len(record) != 5+len(content)+1+23+16 {
		t.Fatalf("record length = %d", len(record))
	}
	if ContentType(record[0]) != ContentTypeApplicationData ||
		binary.BigEndian.Uint16(record[1:3]) != 0x0303 {
		t.Fatalf("bad outer header: %x", record[:5])
	}
	if got := binary.BigEndian.Uint16(record[3:5]); int(got) != len(record)-5 {
		t.Fatalf("ciphertext length = %d, want %d", got, len(record)-5)
	}
	typ, plaintext, err := receiver.Open(record)
	if err != nil {
		t.Fatal(err)
	}
	if typ != ContentTypeApplicationData || !bytes.Equal(plaintext, content) {
		t.Fatalf("round trip = %s %q", typ, plaintext)
	}
	if sender.Sequence() != 1 || receiver.Sequence() != 1 {
		t.Fatalf("sequences = %d/%d, want 1/1", sender.Sequence(), receiver.Sequence())
	}
}

func TestRecordRejectsAllZeroInnerPlaintext(t *testing.T) {
	d := testDirectionalKeys(t)
	inner := make([]byte, 48)
	header := []byte{23, 3, 3, 0, byte(len(inner) + 16)}
	nonce := NonceForSequence(d.IV(), 0)
	ciphertext := d.aead.Seal(nil, nonce, inner, header)
	record := append(append([]byte{}, header...), ciphertext...)

	_, _, err := d.Open(record)
	if !errors.Is(err, ErrUnexpectedMessage) {
		t.Fatalf("all-zero plaintext: got %v, want ErrUnexpectedMessage", err)
	}
	if d.Sequence() != 0 {
		t.Fatalf("failed Open advanced sequence to %d", d.Sequence())
	}
}

func TestRecordRejectsOversizeDecryptedContent(t *testing.T) {
	d := testDirectionalKeys(t)
	inner := make([]byte, MaxPlaintextLength+2)
	inner[len(inner)-1] = byte(ContentTypeApplicationData)
	ciphertextLen := len(inner) + 16
	header := []byte{23, 3, 3, byte(ciphertextLen >> 8), byte(ciphertextLen)}
	nonce := NonceForSequence(d.IV(), 0)
	ciphertext := d.aead.Seal(nil, nonce, inner, header)
	record := append(append([]byte{}, header...), ciphertext...)

	_, _, err := d.Open(record)
	if !errors.Is(err, ErrRecordOverflow) {
		t.Fatalf("oversize inner plaintext: got %v, want ErrRecordOverflow", err)
	}
}

func TestRecordLimitsAndTamper(t *testing.T) {
	sender := testDirectionalKeys(t)
	receiver := testDirectionalKeys(t)
	if _, err := sender.Seal(ContentTypeApplicationData, make([]byte, MaxPlaintextLength+1), 0); !errors.Is(err, ErrRecordOverflow) {
		t.Fatalf("oversize content: got %v", err)
	}
	if _, err := sender.Seal(ContentTypeApplicationData, []byte("x"), MaxCiphertextLength); !errors.Is(err, ErrRecordOverflow) {
		t.Fatalf("oversize padding: got %v", err)
	}

	record, err := sender.Seal(ContentTypeApplicationData, make([]byte, MaxPlaintextLength), 0)
	if err != nil {
		t.Fatalf("max-size content should be legal: %v", err)
	}
	if _, _, err := receiver.Open(record); err != nil {
		t.Fatalf("open max-size content: %v", err)
	}

	header := []byte{23, 3, 3, 0x41, 0x01} // 16641 > 2^14+256
	if _, _, err := receiver.Open(header); !errors.Is(err, ErrRecordOverflow) {
		t.Fatalf("oversize ciphertext: got %v", err)
	}

	record, err = sender.Seal(ContentTypeApplicationData, []byte("tamper me"), 0)
	if err != nil {
		t.Fatal(err)
	}
	record[len(record)-1] ^= 0x80
	if _, _, err := receiver.Open(record); !errors.Is(err, ErrBadRecordMAC) {
		t.Fatalf("tampered tag: got %v", err)
	}
}

func TestRecordSequenceExhaustion(t *testing.T) {
	d := testDirectionalKeys(t)
	d.SetSequence(math.MaxUint64 - 1)
	if _, err := d.Seal(ContentTypeApplicationData, []byte("last usable nonce"), 0); err != nil {
		t.Fatalf("Seal at MaxUint64-1: %v", err)
	}
	if d.Sequence() != math.MaxUint64 {
		t.Fatalf("sequence = %d, want MaxUint64", d.Sequence())
	}
	d.SetSequence(math.MaxUint64)
	if _, err := d.Seal(ContentTypeApplicationData, []byte("no nonce reuse"), 0); !errors.Is(err, ErrSequenceExhausted) {
		t.Fatalf("Seal at MaxUint64: got %v", err)
	}
}

func TestRecordPaddingMustBeZero(t *testing.T) {
	d := testDirectionalKeys(t)
	if _, err := d.SealWithPadding(ContentTypeApplicationData, []byte("x"), []byte{0, 1}); err == nil {
		t.Fatal("non-zero padding accepted")
	}
}

func TestKeyUpdateDirectionsAndGenerations(t *testing.T) {
	suite := TLS_AES_128_GCM_SHA256
	clientSecret := mustHex(t,
		"b3eddb126e067f35a780b3abf45e2d8f3b1a950738f52e9600746a0e27a55a21")
	serverSecret := mustHex(t,
		"b67b7d690cc16c4e75e54213cb2d37b4e9c912bcded9105d42befd59d391ad38")
	client, err := NewRecordLayer(suite, serverSecret, clientSecret)
	if err != nil {
		t.Fatal(err)
	}
	server, err := NewRecordLayer(suite, clientSecret, serverSecret)
	if err != nil {
		t.Fatal(err)
	}

	sendAndReceive := func(from, to *RecordLayer, message string) {
		t.Helper()
		record, err := from.Seal(ContentTypeApplicationData, []byte(message), 0)
		if err != nil {
			t.Fatal(err)
		}
		typ, got, err := to.Open(record)
		if err != nil {
			t.Fatal(err)
		}
		if typ != ContentTypeApplicationData || string(got) != message {
			t.Fatalf("payload = %s %q", typ, got)
		}
	}

	sendAndReceive(client, server, "gen0 client")
	sendAndReceive(server, client, "gen0 server")

	for round := 0; round < 3; round++ {
		updateRecord, err := client.SendKeyUpdate(UpdateRequested)
		if err != nil {
			t.Fatal(err)
		}
		if client.WriteGeneration() != uint64(round+1) || client.WriteSequence() != 0 {
			t.Fatalf("client write generation/seq = %d/%d", client.WriteGeneration(), client.WriteSequence())
		}
		typ, keyUpdateMessage, err := server.Open(updateRecord)
		if err != nil {
			t.Fatal(err)
		}
		if typ != ContentTypeHandshake {
			t.Fatalf("KeyUpdate record type = %s", typ)
		}
		request, err := ParseKeyUpdate(keyUpdateMessage)
		if err != nil || request != UpdateRequested {
			t.Fatalf("parse KeyUpdate = %v, %v", request, err)
		}
		responseRecord, err := server.HandleKeyUpdate(keyUpdateMessage)
		if err != nil {
			t.Fatal(err)
		}
		if server.ReadGeneration() != uint64(round+1) || server.ReadSequence() != 0 {
			t.Fatalf("server read generation/seq = %d/%d", server.ReadGeneration(), server.ReadSequence())
		}
		if server.WriteGeneration() != uint64(round+1) || server.WriteSequence() != 0 {
			t.Fatalf("server write generation/seq = %d/%d", server.WriteGeneration(), server.WriteSequence())
		}
		if responseRecord == nil {
			t.Fatal("update_requested did not return a response")
		}
		typ, responseMessage, err := client.Open(responseRecord)
		if err != nil {
			t.Fatal(err)
		}
		if typ != ContentTypeHandshake {
			t.Fatalf("response record type = %s", typ)
		}
		if response, err := client.HandleKeyUpdate(responseMessage); err != nil || response != nil {
			t.Fatalf("client response handling = %x, %v", response, err)
		}
		if client.ReadGeneration() != uint64(round+1) || client.ReadSequence() != 0 {
			t.Fatalf("client read generation/seq = %d/%d", client.ReadGeneration(), client.ReadSequence())
		}

		sendAndReceive(client, server, "after requested update")
		sendAndReceive(server, client, "server after requested update")
	}

	writeGeneration := server.WriteGeneration()
	updateRecord, err := client.SendKeyUpdate(UpdateNotRequested)
	if err != nil {
		t.Fatal(err)
	}
	_, message, err := server.Open(updateRecord)
	if err != nil {
		t.Fatal(err)
	}
	response, err := server.HandleKeyUpdate(message)
	if err != nil {
		t.Fatal(err)
	}
	if response != nil {
		t.Fatal("update_not_requested produced a response")
	}
	if server.WriteGeneration() != writeGeneration {
		t.Fatal("update_not_requested advanced the peer write generation")
	}
	if server.ReadGeneration() != 4 {
		t.Fatalf("server read generation = %d, want 4", server.ReadGeneration())
	}
	sendAndReceive(client, server, "one-way update")
	sendAndReceive(server, client, "other direction unchanged")
}

func TestRecordConcurrentFramesStayWithinGeneration(t *testing.T) {
	sender := testDirectionalKeys(t)
	const count = 128
	records := make([][]byte, count)
	errs := make([]error, count)
	done := make(chan struct{}, count)
	for i := 0; i < count; i++ {
		go func(i int) {
			records[i], errs[i] = sender.Seal(ContentTypeApplicationData, []byte("frame"), 0)
			done <- struct{}{}
		}(i)
	}
	for i := 0; i < count; i++ {
		<-done
	}
	for i := 0; i < count; i++ {
		if errs[i] != nil {
			t.Fatalf("record %d: %v", i, errs[i])
		}
	}
	if sender.Sequence() != count {
		t.Fatalf("sequence = %d, want %d", sender.Sequence(), count)
	}
	seen := make(map[string]struct{}, count)
	for i := 0; i < count; i++ {
		if _, ok := seen[string(records[i])]; ok {
			t.Fatalf("duplicate ciphertext for record %d", i)
		}
		seen[string(records[i])] = struct{}{}
	}
}
