package tls13

import (
	"crypto/ecdh"
	"encoding/hex"
	"errors"
	"testing"
)

func mustHex(t *testing.T, value string) []byte {
	t.Helper()
	out, err := hex.DecodeString(value)
	if err != nil {
		t.Fatalf("decode hex: %v", err)
	}
	return out
}

func assertHex(t *testing.T, label string, got []byte, wantHex string) {
	t.Helper()
	want := mustHex(t, wantHex)
	if string(got) != string(want) {
		t.Fatalf("%s mismatch\n got %x\nwant %x", label, got, want)
	}
}

func TestHkdfLabelEncoding(t *testing.T) {
	got, err := EncodeHkdfLabel(16, "key", nil)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "HkdfLabel(key)", got, "001009746c733133206b657900")

	got, err = EncodeHkdfLabel(32, "finished", nil)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "HkdfLabel(finished)", got, "00200e746c7331332066696e697368656400")

	context := mustHex(t, "aabbcc")
	got, err = EncodeHkdfLabel(0x1234, "x", context)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "HkdfLabel(x)", got, "123407746c733133207803aabbcc")
}

func TestRFC8448SimpleHandshakeKeySchedule(t *testing.T) {
	clientPrivate := mustHex(t, "49af42ba7f7994852d713ef2784bcbcaa7911de26adc5642cb634540e7ea5005")
	serverPrivate := mustHex(t, "b1580eeadf6dd589b8ef4f2d5652578cc810e9980191ec8d058308cea216a21e")

	clientKey, err := ecdh.X25519().NewPrivateKey(clientPrivate)
	if err != nil {
		t.Fatal(err)
	}
	serverKey, err := ecdh.X25519().NewPrivateKey(serverPrivate)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "client public key", clientKey.PublicKey().Bytes(),
		"99381de560e4bd43d23d8e435a7dbafeb3c06e51c13cae4d5413691e529aaf2c")
	assertHex(t, "server public key", serverKey.PublicKey().Bytes(),
		"c9828876112095fe66762bdbf7c672e156d6cc253b833df1dd69b1b04e751f0f")

	sharedSecret, err := clientKey.ECDH(serverKey.PublicKey())
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "(EC)DHE shared secret", sharedSecret,
		"8bd4054fb55b9d63fdfbacf9f04b9f0d35e6d63f537563efd46272900f89492d")

	ks, err := NewKeySchedule(TLS_AES_128_GCM_SHA256, nil)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "early secret", ks.EarlySecret(),
		"33ad0a1c607ec03b09e6cd9893680ce210adf300aa1f2660e1b22e10f170f92a")

	derived, err := ks.DerivedSecret(ks.EarlySecret())
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "derived early secret", derived,
		"6f2615a108c702c5678f54fc9dbab69716c076189c48250cebeac3576c3611ba")

	handshakeSecret, err := ks.DeriveHandshakeSecret(sharedSecret)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "handshake secret", handshakeSecret,
		"1dc826e93606aa6fdc0aadc12f741b01046aa6b99f691ed221a9f0ca043fbeac")

	// Transcript-Hash(ClientHello...ServerHello) from RFC 8448, Section 3.
	transcriptHash := mustHex(t, "860c06edc07858ee8e78f0e7428c58edd6b43f2ca3e6e95f02ed063cf0e1cad8")
	secrets, err := ks.DeriveHandshakeTrafficSecrets(transcriptHash)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "client_handshake_traffic_secret", secrets.Client,
		"b3eddb126e067f35a780b3abf45e2d8f3b1a950738f52e9600746a0e27a55a21")
	assertHex(t, "server_handshake_traffic_secret", secrets.Server,
		"b67b7d690cc16c4e75e54213cb2d37b4e9c912bcded9105d42befd59d391ad38")

	clientKeyBytes, clientIV, err := TrafficKeyIV(TLS_AES_128_GCM_SHA256, secrets.Client)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "client handshake key", clientKeyBytes, "dbfaa693d1762c5b666af5d950258d01")
	assertHex(t, "client handshake IV", clientIV, "5bd3c71b836e0b76bb73265f")

	serverKeyBytes, serverIV, err := TrafficKeyIV(TLS_AES_128_GCM_SHA256, secrets.Server)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "server handshake key", serverKeyBytes, "3fce516009c21727d0f2e4e86ee403bc")
	assertHex(t, "server handshake IV", serverIV, "5d313eb2671276ee13000b30")

	clientFinishedKey, err := FinishedKey(TLS_AES_128_GCM_SHA256, secrets.Client)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "client finished_key", clientFinishedKey,
		"b80ad01015fb2f0bd65ff7d4da5d6bf83f84821d1f87fdc7d3c75b5a7b42d9c4")
	serverFinishedKey, err := FinishedKey(TLS_AES_128_GCM_SHA256, secrets.Server)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "server finished_key", serverFinishedKey,
		"008d3b66f816ea559f96b537e885c31fc068bf492c652f01f288a1d8cdc19fc8")

	masterSecret, err := ks.DeriveMasterSecret()
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "master secret", masterSecret,
		"18df06843d13a08bf2a449844c5f8a478001bc4d4c627984d5a41da8d0402919")

	updatedClient, err := UpdateTrafficSecret(TLS_AES_128_GCM_SHA256, secrets.Client)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "client traffic update", updatedClient,
		"7c1b48380af13a741e2e8b2f6ab3defd71d3b82a83107f8e21289cc8384dfbe7")
	updatedServer, err := UpdateTrafficSecret(TLS_AES_128_GCM_SHA256, secrets.Server)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "server traffic update", updatedServer,
		"c5847ffa1bfea2d5c409eee45d2813181327a78a52ee6d02d8a5e10fbf0fface")

	// RFC 8448 server_application_traffic_secret_0 and its record keys.
	serverApplicationSecret := mustHex(t,
		"a11af9f05531f856ad47116b45a950328204b4f44bfb6b3a4b4f1f3fcb631643")
	appKey, appIV, err := TrafficKeyIV(TLS_AES_128_GCM_SHA256, serverApplicationSecret)
	if err != nil {
		t.Fatal(err)
	}
	assertHex(t, "server application key", appKey, "9f02283b6c9c07efc26bb9f2ac92e356")
	assertHex(t, "server application IV", appIV, "cf782b88dd83549aadf1e984")
}

func TestFinishedHMACKnownKey(t *testing.T) {
	// The finished_key is RFC 8448's server_handshake_traffic_secret expanded
	// with "finished". This checks the exact HMAC construction; the callers'
	// transcript hashes are covered by the handshake state-machine tests.
	serverHandshakeSecret := mustHex(t,
		"b67b7d690cc16c4e75e54213cb2d37b4e9c912bcded9105d42befd59d391ad38")
	transcriptHash := mustHex(t,
		"860c06edc07858ee8e78f0e7428c58edd6b43f2ca3e6e95f02ed063cf0e1cad8")
	got, err := FinishedVerifyData(TLS_AES_128_GCM_SHA256, serverHandshakeSecret, transcriptHash)
	if err != nil {
		t.Fatal(err)
	}
	// Independently calculated HMAC-SHA256(finished_key, transcriptHash).
	assertHex(t, "finished HMAC", got,
		"2b473488b0e9d7085d0bff61acdd4efe3b04054b306c3996352155ba24b50387")
	if err := VerifyFinishedData(TLS_AES_128_GCM_SHA256, serverHandshakeSecret, transcriptHash, got); err != nil {
		t.Fatal(err)
	}
	got[0] ^= 1
	if err := VerifyFinishedData(TLS_AES_128_GCM_SHA256, serverHandshakeSecret, transcriptHash, got); !errors.Is(err, ErrFinishedVerification) {
		t.Fatalf("tampered verify_data: got %v, want ErrFinishedVerification", err)
	}
}

func TestSHA384KeyScheduleAndRecordRoundTrip(t *testing.T) {
	const suite = TLS_AES_256_GCM_SHA384
	ks, err := NewKeySchedule(suite, []byte("psk"))
	if err != nil {
		t.Fatal(err)
	}
	hs, err := ks.DeriveHandshakeSecret([]byte("shared"))
	if err != nil {
		t.Fatal(err)
	}
	empty := suite.NewHash()
	th := empty.Sum(nil)
	secrets, err := ks.DeriveHandshakeTrafficSecrets(th)
	if err != nil {
		t.Fatal(err)
	}
	if len(secrets.Client) != suite.HashSize() || len(secrets.Server) != suite.HashSize() {
		t.Fatalf("SHA-384 secret lengths: %d/%d", len(secrets.Client), len(secrets.Server))
	}
	key, iv, err := TrafficKeyIV(suite, secrets.Client)
	if err != nil {
		t.Fatal(err)
	}
	if len(key) != 32 || len(iv) != 12 {
		t.Fatalf("SHA-384 key/iv lengths: %d/%d", len(key), len(iv))
	}
	if len(hs) != 48 {
		t.Fatalf("SHA-384 handshake secret length = %d", len(hs))
	}

	sender, err := NewDirectionalKeys(suite, secrets.Client)
	if err != nil {
		t.Fatal(err)
	}
	receiver, err := NewDirectionalKeys(suite, secrets.Client)
	if err != nil {
		t.Fatal(err)
	}
	record, err := sender.Seal(ContentTypeApplicationData, []byte("sha384 record"), 11)
	if err != nil {
		t.Fatal(err)
	}
	typ, plaintext, err := receiver.Open(record)
	if err != nil {
		t.Fatal(err)
	}
	if typ != ContentTypeApplicationData || string(plaintext) != "sha384 record" {
		t.Fatalf("round trip = %s %q", typ, plaintext)
	}
}
