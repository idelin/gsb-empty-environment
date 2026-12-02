package radius_test

import (
	"bytes"
	"crypto/md5"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"math/rand"
	"net"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-1e76989061/radius"
)

const testSecret = "xyzzy5461"

var testRequestAuthenticator = [16]byte{
	0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
	0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e, 0x2f,
}

// RFC 2865 section 7.1 uses nemo / arctangent / xyzzy5461 and the same
// attribute layout and Length=56. The fixed Request Authenticator below
// makes the hidden-password and security bytes deterministic.
const rfc2865ExampleRequestHex = "" +
	"01000038" +
	"202122232425262728292a2b2c2d2e2f" +
	"01066e656d6f" +
	"02121383b5627cdf3a5af99d76e43dec5781" +
	"0406c0a80110" +
	"050600000003"

const rfc2865RequestWithMAHex = "" +
	"0100004a" +
	"202122232425262728292a2b2c2d2e2f" +
	"01066e656d6f" +
	"02121383b5627cdf3a5af99d76e43dec5781" +
	"0406c0a80110" +
	"050600000003" +
	"501200f8d139dc7f19506a2e1a325a449450"

// Independent reference calculation of the RFC 2869/RFC 3579 response
// Message-Authenticator followed by the RFC 2865 Response Authenticator.
const rfc2865ExampleResponseHex = "" +
	"0200002c" +
	"3749c968b4323bd0bc5a4a048ab4c730" +
	"01066e656d6f" +
	"5012b3f5a10eeee30cda9e103b3331a36fc1"

func mustDecodeHex(t *testing.T, value string) []byte {
	t.Helper()
	decoded, err := hex.DecodeString(value)
	if err != nil {
		t.Fatalf("decode hex: %v", err)
	}
	return decoded
}

func cloneBytes(value []byte) []byte {
	return append([]byte(nil), value...)
}

func uint32Attribute(attributeType uint8, value uint32) radius.Attribute {
	raw := make([]byte, 4)
	binary.BigEndian.PutUint32(raw, value)
	return radius.Attribute{Type: attributeType, Value: raw}
}

func TestRFC2865UserPasswordVectorAndMultiBlocks(t *testing.T) {
	expectedCipher := mustDecodeHex(t, "1383b5627cdf3a5af99d76e43dec5781")

	cipher, err := radius.EncryptUserPassword(
		[]byte("arctangent"), testRequestAuthenticator[:], []byte(testSecret),
	)
	if err != nil {
		t.Fatalf("EncryptUserPassword: %v", err)
	}
	if !bytes.Equal(cipher, expectedCipher) {
		t.Fatalf("cipher = %s, want %s", hex.EncodeToString(cipher), hex.EncodeToString(expectedCipher))
	}

	padded, err := radius.DecryptUserPasswordPadded(cipher, testRequestAuthenticator[:], []byte(testSecret))
	if err != nil {
		t.Fatalf("DecryptUserPasswordPadded: %v", err)
	}
	wantPadded := append([]byte("arctangent"), make([]byte, 6)...)
	if !bytes.Equal(padded, wantPadded) {
		t.Fatalf("padded plaintext = %x, want %x", padded, wantPadded)
	}

	password, err := radius.DecryptUserPassword(cipher, testRequestAuthenticator[:], []byte(testSecret))
	if err != nil {
		t.Fatalf("DecryptUserPassword: %v", err)
	}
	if string(password) != "arctangent" {
		t.Fatalf("password = %q", password)
	}

	for _, length := range []int{1, 15, 16, 17, 31, 32, 33, 47, 48, 64, 128} {
		password := bytes.Repeat([]byte("A"), length)
		ciphertext, err := radius.EncryptUserPassword(password, testRequestAuthenticator[:], []byte(testSecret))
		if err != nil {
			t.Fatalf("encrypt length %d: %v", length, err)
		}
		if expectedBlocks := (length + 15) / 16; len(ciphertext) != expectedBlocks*16 {
			t.Fatalf("length %d: ciphertext length %d, want %d", length, len(ciphertext), expectedBlocks*16)
		}
		decrypted, err := radius.DecryptUserPassword(ciphertext, testRequestAuthenticator[:], []byte(testSecret))
		if err != nil {
			t.Fatalf("decrypt length %d: %v", length, err)
		}
		if !bytes.Equal(decrypted, password) {
			t.Fatalf("length %d round trip mismatch: got %d bytes", length, len(decrypted))
		}
	}
}

func TestDecodeEncodeRFC2865Example(t *testing.T) {
	raw := mustDecodeHex(t, rfc2865ExampleRequestHex)
	packet, err := radius.DecodePacket(raw)
	if err != nil {
		t.Fatalf("DecodePacket: %v", err)
	}
	if packet.Code != radius.CodeAccessRequest || packet.Identifier != 0 {
		t.Fatalf("header = code %d id %d", packet.Code, packet.Identifier)
	}
	if packet.Authenticator != testRequestAuthenticator {
		t.Fatalf("authenticator = %x", packet.Authenticator)
	}
	if len(packet.Attributes) != 4 {
		t.Fatalf("attribute count = %d, want 4", len(packet.Attributes))
	}

	userName, ok := packet.GetAttribute(radius.AttrUserName)
	if !ok || string(userName.Value) != "nemo" {
		t.Fatalf("User-Name = %#v ok=%v", userName, ok)
	}
	userPassword, ok := packet.GetAttribute(radius.AttrUserPassword)
	if !ok || !bytes.Equal(userPassword.Value, mustDecodeHex(t, "1383b5627cdf3a5af99d76e43dec5781")) {
		t.Fatalf("User-Password = %x ok=%v", userPassword.Value, ok)
	}
	nasIP, ok := packet.GetAttribute(radius.AttrNASIPAddress)
	if !ok || !bytes.Equal(nasIP.Value, net.ParseIP("192.168.1.16").To4()) {
		t.Fatalf("NAS-IP = %x ok=%v", nasIP.Value, ok)
	}
	nasPort, ok := packet.GetAttribute(radius.AttrNASPort)
	if !ok || binary.BigEndian.Uint32(nasPort.Value) != 3 {
		t.Fatalf("NAS-Port = %x ok=%v", nasPort.Value, ok)
	}

	encoded, err := packet.Encode()
	if err != nil {
		t.Fatalf("Encode: %v", err)
	}
	if !bytes.Equal(encoded, raw) {
		t.Fatalf("canonical encoding differs:\n got %x\nwant %x", encoded, raw)
	}

	withTrailingPadding := append(cloneBytes(raw), 0xde, 0xad)
	if _, err := radius.DecodePacket(withTrailingPadding); err != nil {
		t.Fatalf("trailing RFC padding should be ignored: %v", err)
	}
}

func TestRequestMessageAuthenticatorVectorAndTampering(t *testing.T) {
	raw := mustDecodeHex(t, rfc2865ExampleRequestHex)
	request, err := radius.ParsePacket(raw)
	if err != nil {
		t.Fatalf("ParsePacket: %v", err)
	}

	signed, err := radius.SignAccessRequest(request, []byte(testSecret))
	if err != nil {
		t.Fatalf("SignAccessRequest: %v", err)
	}
	wantSigned := mustDecodeHex(t, rfc2865RequestWithMAHex)
	if !bytes.Equal(signed, wantSigned) {
		t.Fatalf("signed request =\n%s\nwant\n%s", hex.EncodeToString(signed), hex.EncodeToString(wantSigned))
	}
	if err := radius.VerifyMessageAuthenticator(signed, []byte(testSecret)); err != nil {
		t.Fatalf("VerifyMessageAuthenticator: %v", err)
	}

	if err := radius.VerifyMessageAuthenticator(raw, []byte(testSecret)); !errors.Is(err, radius.ErrMessageAuthenticator) {
		t.Fatalf("missing MA error = %v, want ErrMessageAuthenticator", err)
	}
	if err := radius.VerifyMessageAuthenticator(signed, []byte("wrong-secret")); !errors.Is(err, radius.ErrMessageAuthenticator) {
		t.Fatalf("wrong secret error = %v", err)
	}

	tamperCases := map[string]int{
		"message authenticator value": len(signed) - 1,
		"request authenticator":       8,
		"user name attribute":         22,
	}
	for name, offset := range tamperCases {
		t.Run(name, func(t *testing.T) {
			tampered := cloneBytes(signed)
			tampered[offset] ^= 0x01
			err := radius.VerifyMessageAuthenticator(tampered, []byte(testSecret))
			if !errors.Is(err, radius.ErrMessageAuthenticator) {
				t.Fatalf("tampered %s: error=%v, want ErrMessageAuthenticator", name, err)
			}
		})
	}

	malformedMA := append(cloneBytes(raw), byte(radius.AttrMessageAuthenticator), byte(17))
	malformedMA = append(malformedMA, make([]byte, 15)...)
	if err := radius.VerifyMessageAuthenticator(malformedMA, []byte(testSecret)); !errors.Is(err, radius.ErrMessageAuthenticator) {
		t.Fatalf("malformed MA length error = %v", err)
	}
}

func TestResponseAuthenticatorAndMessageAuthenticatorVector(t *testing.T) {
	request, err := radius.DecodePacket(mustDecodeHex(t, rfc2865ExampleRequestHex))
	if err != nil {
		t.Fatal(err)
	}
	response := radius.NewPacket(radius.CodeAccessAccept, request.Identifier)
	response.AddAttribute(radius.Attribute{Type: radius.AttrUserName, Value: []byte("nemo")})

	signedResponse, err := radius.SignResponse(response, request, []byte(testSecret))
	if err != nil {
		t.Fatalf("SignResponse: %v", err)
	}
	wantResponse := mustDecodeHex(t, rfc2865ExampleResponseHex)
	if !bytes.Equal(signedResponse, wantResponse) {
		t.Fatalf("signed response =\n%s\nwant\n%s", hex.EncodeToString(signedResponse), hex.EncodeToString(wantResponse))
	}
	if err := radius.VerifyResponse(signedResponse, request, []byte(testSecret)); err != nil {
		t.Fatalf("VerifyResponse: %v", err)
	}
	if err := radius.VerifyResponseAuthenticator(signedResponse, request.Authenticator, []byte(testSecret)); err != nil {
		t.Fatalf("VerifyResponseAuthenticator: %v", err)
	}
	if err := radius.VerifyResponseMessageAuthenticator(signedResponse, request.Authenticator, []byte(testSecret)); err != nil {
		t.Fatalf("VerifyResponseMessageAuthenticator: %v", err)
	}

	t.Run("tampered response authenticator", func(t *testing.T) {
		tampered := cloneBytes(signedResponse)
		tampered[4] ^= 0x01
		err := radius.VerifyResponseAuthenticator(tampered, request.Authenticator, []byte(testSecret))
		if !errors.Is(err, radius.ErrResponseAuthenticator) {
			t.Fatalf("error = %v, want ErrResponseAuthenticator", err)
		}
		if err := radius.VerifyResponse(tampered, request, []byte(testSecret)); err == nil {
			t.Fatal("combined verification accepted tampered Response Authenticator")
		}
	})

	t.Run("tampered message authenticator", func(t *testing.T) {
		tampered := cloneBytes(signedResponse)
		tampered[len(tampered)-1] ^= 0xff
		err := radius.VerifyResponseMessageAuthenticator(tampered, request.Authenticator, []byte(testSecret))
		if !errors.Is(err, radius.ErrMessageAuthenticator) {
			t.Fatalf("error = %v, want ErrMessageAuthenticator", err)
		}
	})

	t.Run("tampered attribute", func(t *testing.T) {
		tampered := cloneBytes(signedResponse)
		tampered[22] ^= 0x01
		if err := radius.VerifyResponseAuthenticator(tampered, request.Authenticator, []byte(testSecret)); !errors.Is(err, radius.ErrResponseAuthenticator) {
			t.Fatalf("response auth error = %v", err)
		}
		if err := radius.VerifyResponseMessageAuthenticator(tampered, request.Authenticator, []byte(testSecret)); !errors.Is(err, radius.ErrMessageAuthenticator) {
			t.Fatalf("response MA error = %v", err)
		}
	})

	t.Run("wrong request authenticator", func(t *testing.T) {
		wrongRequest := request.Clone()
		wrongRequest.Authenticator[0] ^= 0x01
		if err := radius.VerifyResponse(signedResponse, wrongRequest, []byte(testSecret)); err == nil {
			t.Fatal("response verified with wrong Request Authenticator")
		}
	})

	authenticatorOnly := radius.NewPacket(radius.CodeAccessAccept, request.Identifier)
	authenticatorOnly.AddAttribute(radius.Attribute{Type: radius.AttrReplyMessage, Value: []byte("ok")})
	encoded, err := radius.SignResponseAuthenticator(authenticatorOnly, request, []byte(testSecret))
	if err != nil {
		t.Fatal(err)
	}
	if err := radius.VerifyResponseAuthenticator(encoded, request.Authenticator, []byte(testSecret)); err != nil {
		t.Fatalf("authenticator-only response: %v", err)
	}
}

func TestAccountingRequestZeroFilledAuthenticator(t *testing.T) {
	request := radius.NewPacket(radius.CodeAccountingRequest, 5)
	request.AddAttribute(uint32Attribute(radius.AttrAcctStatusType, 1))

	signed, err := radius.SignAccountingRequest(request, []byte(testSecret))
	if err != nil {
		t.Fatalf("SignAccountingRequest: %v", err)
	}

	hash := md5.New()
	_, _ = hash.Write(signed[0:4])
	_, _ = hash.Write(make([]byte, 16))
	_, _ = hash.Write(signed[20:])
	_, _ = hash.Write([]byte(testSecret))
	want := hash.Sum(nil)
	if !bytes.Equal(signed[4:20], want) {
		t.Fatalf("accounting authenticator = %x, independent calculation %x", signed[4:20], want)
	}
	if err := radius.VerifyAccountingRequestAuthenticator(signed, []byte(testSecret)); err != nil {
		t.Fatalf("VerifyAccountingRequestAuthenticator: %v", err)
	}

	tampered := cloneBytes(signed)
	tampered[10] ^= 0x80
	if err := radius.VerifyAccountingRequestAuthenticator(tampered, []byte(testSecret)); !errors.Is(err, radius.ErrAccountingAuthenticator) {
		t.Fatalf("tampered accounting auth error = %v", err)
	}
}

func TestVSANestedSubAttributes(t *testing.T) {
	vsa, err := radius.EncodeVSA(9, 1, []byte("shell:user=alice"))
	if err != nil {
		t.Fatalf("EncodeVSA: %v", err)
	}
	if vsa.Type != radius.AttrVendorSpecific || len(vsa.Value) != 22 {
		t.Fatalf("VSA header/value = type %d len %d", vsa.Type, len(vsa.Value))
	}
	if vsa.Value[4] != 1 || vsa.Value[5] != 18 {
		t.Fatalf("vendor TLV header = %#x", vsa.Value[4:6])
	}

	decoded, err := radius.DecodeVSA(vsa)
	if err != nil {
		t.Fatalf("DecodeVSA: %v", err)
	}
	if decoded.VendorID != 9 || decoded.VendorType != 1 || string(decoded.Value) != "shell:user=alice" {
		t.Fatalf("decoded VSA = %+v", decoded)
	}

	chain := []radius.VendorAttribute{
		{VendorID: 9, VendorType: 1, Value: []byte("Cisco-AVPair=first")},
		{VendorID: 9, VendorType: 2, Value: []byte("second-value")},
	}
	chainAttribute, err := radius.EncodeVSAs(9, chain)
	if err != nil {
		t.Fatalf("EncodeVSAs chain: %v", err)
	}
	items, err := radius.DecodeVSAs(chainAttribute)
	if err != nil {
		t.Fatalf("DecodeVSAs chain: %v", err)
	}
	if len(items) != 2 || items[0].VendorType != 1 || string(items[0].Value) != "Cisco-AVPair=first" ||
		items[1].VendorType != 2 || string(items[1].Value) != "second-value" {
		t.Fatalf("chain decoded incorrectly: %+v", items)
	}

	packet := radius.NewPacket(radius.CodeAccessRequest, 1)
	packet.AddAttribute(chainAttribute)
	packetVSAs, err := packet.VSAs()
	if err != nil || len(packetVSAs) != 2 {
		t.Fatalf("Packet.VSAs = %+v err=%v", packetVSAs, err)
	}

	malformed := []radius.Attribute{
		{Type: radius.AttrVendorSpecific, Value: []byte{0, 0, 0, 9, 1}},
		{Type: radius.AttrVendorSpecific, Value: append([]byte{0, 0, 0, 9}, 1, 200)},
		{Type: radius.AttrUserName, Value: []byte("not-vsa")},
	}
	for index, attribute := range malformed {
		if _, err := radius.DecodeVSAs(attribute); err == nil {
			t.Fatalf("malformed VSA case %d was accepted", index)
		}
	}
}

func TestLongAttributeFragmentationAndConcat(t *testing.T) {
	logical := bytes.Repeat([]byte("L"), 600)
	chunks, err := radius.EncodeLongExtended(7, logical)
	if err != nil {
		t.Fatalf("EncodeLongExtended: %v", err)
	}
	if len(chunks) != 3 {
		t.Fatalf("chunk count = %d, want 3", len(chunks))
	}
	if chunks[0].Type != radius.AttrLongExtended1 || chunks[0].Value[0] != radius.LongExtendedMore ||
		chunks[0].Value[1] != 7 || len(chunks[0].Value) != radius.MaxAttributeValueLength {
		t.Fatalf("first fragment malformed: %+v", chunks[0])
	}
	if chunks[1].Value[0] != radius.LongExtendedMore || len(chunks[1].Value) != 253 {
		t.Fatalf("middle fragment malformed: %+v", chunks[1])
	}
	if chunks[2].Value[0] != 0 || chunks[2].Value[1] != 7 || len(chunks[2].Value) != 100 {
		t.Fatalf("last fragment malformed: %+v", chunks[2])
	}

	packet := radius.NewPacket(radius.CodeAccessRequest, 42)
	packet.Authenticator = testRequestAuthenticator
	packet.AddAttribute(radius.Attribute{Type: radius.AttrUserName, Value: []byte("long-user")})
	packet.Attributes = append(packet.Attributes, chunks...)
	raw, err := packet.Encode()
	if err != nil {
		t.Fatalf("encode fragmented packet: %v", err)
	}
	decoded, err := radius.DecodePacket(raw)
	if err != nil {
		t.Fatalf("decode fragmented packet: %v", err)
	}
	longAttributes, err := radius.DecodeLongExtended(decoded.Attributes)
	if err != nil {
		t.Fatalf("DecodeLongExtended: %v", err)
	}
	if len(longAttributes) != 1 || longAttributes[0].ExtendedType != 7 || !bytes.Equal(longAttributes[0].Value, logical) {
		t.Fatalf("reassembled long value mismatch: count=%d", len(longAttributes))
	}
	methodLong, err := decoded.LongExtended()
	if err != nil || !bytes.Equal(methodLong[0].Value, logical) {
		t.Fatalf("Packet.LongExtended mismatch: %+v err=%v", methodLong, err)
	}

	if _, err := radius.DecodeLongExtended([]radius.Attribute{chunks[0]}); !errors.Is(err, radius.ErrInvalidLongExtended) {
		t.Fatalf("incomplete M chain error = %v", err)
	}
	badLengthFragment := radius.Attribute{Type: radius.AttrLongExtended1, Value: []byte{radius.LongExtendedMore, 7, 1, 2, 3}}
	if _, err := radius.DecodeLongExtended([]radius.Attribute{badLengthFragment}); !errors.Is(err, radius.ErrInvalidLongExtended) {
		t.Fatalf("bad M length error = %v", err)
	}
	otherExtended, err := radius.EncodeLongExtended(8, bytes.Repeat([]byte("X"), 300))
	if err != nil {
		t.Fatal(err)
	}
	mismatchedChain := []radius.Attribute{chunks[0], otherExtended[0]}
	if _, err := radius.DecodeLongExtended(mismatchedChain); !errors.Is(err, radius.ErrInvalidLongExtended) {
		t.Fatalf("mismatched Extended-Type error = %v", err)
	}

	concatValue := bytes.Repeat([]byte("C"), 600)
	concatChunks := radius.EncodeConcatAttribute(radius.AttrReplyMessage, concatValue)
	if len(concatChunks) != 3 || len(concatChunks[0].Value) != 253 || len(concatChunks[2].Value) != 94 {
		t.Fatalf("concat chunks = %+v", concatChunks)
	}
	joined, err := radius.JoinConcatChain(concatChunks, radius.AttrReplyMessage)
	if err != nil || !bytes.Equal(joined, concatValue) {
		t.Fatalf("JoinConcatChain = %d bytes err=%v", len(joined), err)
	}
	interspersedConcat := []radius.Attribute{
		concatChunks[0],
		{Type: radius.AttrUserName, Value: []byte("between")},
		concatChunks[1],
	}
	if _, err := radius.JoinConcatChain(interspersedConcat, radius.AttrReplyMessage); !errors.Is(err, radius.ErrConcatNotContiguous) {
		t.Fatalf("interleaved concat error = %v, want ErrConcatNotContiguous", err)
	}

	tooLarge := radius.NewPacket(radius.CodeAccessRequest, 1)
	tooLarge.AddAttribute(radius.Attribute{Type: radius.AttrReplyMessage, Value: make([]byte, 254)})
	if _, err := tooLarge.Encode(); !errors.Is(err, radius.ErrAttributeTooLarge) {
		t.Fatalf("254-byte classic value error = %v", err)
	}
}

func TestMalformedLengthPacketsReturnErrorsWithoutPanic(t *testing.T) {
	cases := []struct {
		name string
		data []byte
	}{
		{"nil", nil},
		{"short header", make([]byte, 19)},
		{"length below header", func() []byte {
			data := make([]byte, 20)
			data[0] = 1
			data[1] = 1
			binary.BigEndian.PutUint16(data[2:4], 19)
			return data
		}()},
		{"length beyond datagram", func() []byte {
			data := make([]byte, 20)
			data[0] = 1
			data[1] = 1
			binary.BigEndian.PutUint16(data[2:4], 65535)
			return data
		}()},
		{"truncated attribute header", func() []byte {
			data := make([]byte, 21)
			data[0] = 1
			data[1] = 1
			binary.BigEndian.PutUint16(data[2:4], 21)
			return data
		}()},
		{"zero attribute length", func() []byte {
			data := make([]byte, 22)
			data[0] = 1
			data[1] = 1
			binary.BigEndian.PutUint16(data[2:4], 22)
			data[20] = 1
			data[21] = 0
			return data
		}()},
		{"attribute beyond packet", func() []byte {
			data := make([]byte, 30)
			data[0] = 1
			data[1] = 1
			binary.BigEndian.PutUint16(data[2:4], 30)
			data[20] = 1
			data[21] = 255
			return data
		}()},
		{"random bytes", func() []byte {
			rng := rand.New(rand.NewSource(7))
			data := make([]byte, rng.Intn(200))
			_, _ = rng.Read(data)
			return data
		}()},
	}

	var requestAuthenticator [16]byte
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			packet, err := radius.DecodePacket(tc.data)
			if err == nil {
				t.Fatalf("DecodePacket accepted malformed packet: %+v", packet)
			}
			_ = radius.VerifyMessageAuthenticator(tc.data, []byte(testSecret))
			_ = radius.VerifyResponseAuthenticator(tc.data, requestAuthenticator, []byte(testSecret))
			_ = radius.VerifyAccountingRequestAuthenticator(tc.data, []byte(testSecret))
		})
	}

	rng := rand.New(rand.NewSource(99))
	validSigned := mustDecodeHex(t, rfc2865RequestWithMAHex)
	for iteration := 0; iteration < 1000; iteration++ {
		data := make([]byte, rng.Intn(512))
		_, _ = rng.Read(data)
		_, _ = radius.DecodePacket(data)
		_ = radius.VerifyMessageAuthenticator(data, []byte(testSecret))

		mutated := cloneBytes(validSigned)
		changes := rng.Intn(6)
		for change := 0; change < changes; change++ {
			if len(mutated) == 0 {
				break
			}
			mutated[rng.Intn(len(mutated))] = byte(rng.Intn(256))
		}
		_, _ = radius.DecodePacket(mutated)
		_ = radius.VerifyMessageAuthenticator(mutated, []byte(testSecret))
	}
}

func TestReplayCacheTTLRequestBindingAndConcurrency(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	clock := func() time.Time { return now }
	cache := radius.NewReplayCacheWithClock(5*time.Second, clock)
	key := radius.NewKey("192.0.2.10:1812", 7)
	request := []byte("identical-request-bytes")
	response := []byte("accept-response-bytes")

	cache.Remember(key, request, response)
	got, ok := cache.Lookup(key, request)
	if !ok || !bytes.Equal(got, response) {
		t.Fatalf("Lookup = %q ok=%v", got, ok)
	}
	got[0] = 'X'
	again, _ := cache.Lookup(key, request)
	if again[0] == 'X' {
		t.Fatal("cache returned mutable response alias")
	}

	if _, ok := cache.Lookup(key, []byte("different-request")); ok {
		t.Fatal("different request bytes reused a request-bound cache entry")
	}
	if cached, ok := cache.Check("192.0.2.10", 7); !ok || !bytes.Equal(cached, response) {
		t.Fatalf("Check normalized key = %q ok=%v", cached, ok)
	}

	now = now.Add(6 * time.Second)
	if count := cache.PurgeExpired(); count != 1 {
		t.Fatalf("PurgeExpired removed %d, want 1", count)
	}
	if _, ok := cache.Check("192.0.2.10", 7); ok {
		t.Fatal("expired cache entry was returned")
	}

	concurrent := radius.NewReplayCache(time.Minute)
	var waitGroup sync.WaitGroup
	for i := 0; i < 64; i++ {
		waitGroup.Add(1)
		go func(index int) {
			defer waitGroup.Done()
			clientIP := fmt.Sprintf("10.0.0.%d", index%16)
			identifier := byte(index)
			payload := []byte{byte(index), 'r', 'e', 's'}
			concurrent.Store(clientIP, identifier, payload)
			if got, ok := concurrent.Check(clientIP, identifier); !ok || !bytes.Equal(got, payload) {
				t.Errorf("concurrent cache check index %d failed: %q %v", index, got, ok)
			}
		}(i)
	}
	waitGroup.Wait()
	if concurrent.ActiveLen() != 16*4 {
		t.Fatalf("active keys = %d, want 64", concurrent.ActiveLen())
	}
}

func TestCacheHandleReusesIdempotentResponse(t *testing.T) {
	cache := radius.NewReplayCache(time.Minute)
	calls := 0
	process := func(request []byte) ([]byte, error) {
		calls++
		return []byte("idempotent-accept"), nil
	}
	request := []byte("radius-request")

	first, replay, err := cache.Handle("198.51.100.20", 3, request, process)
	if err != nil || replay || string(first) != "idempotent-accept" || calls != 1 {
		t.Fatalf("first Handle: response=%q replay=%v err=%v calls=%d", first, replay, err, calls)
	}
	second, replay, err := cache.Handle("198.51.100.20:1812", 3, request, process)
	if err != nil || !replay || !bytes.Equal(second, first) || calls != 1 {
		t.Fatalf("second Handle: response=%q replay=%v err=%v calls=%d", second, replay, err, calls)
	}
	third, replay, err := cache.Handle("198.51.100.20", 3, []byte("different-request"), process)
	if err != nil || replay || calls != 2 || string(third) != "idempotent-accept" {
		t.Fatalf("different request: response=%q replay=%v err=%v calls=%d", third, replay, err, calls)
	}
}

func signedAuthRequest(t *testing.T, identifier byte) []byte {
	t.Helper()
	request := radius.NewPacket(radius.CodeAccessRequest, identifier)
	request.Authenticator = testRequestAuthenticator
	request.AddAttribute(radius.Attribute{Type: radius.AttrUserName, Value: []byte("alice")})
	if err := request.SetUserPassword([]byte("wonderland"), []byte(testSecret)); err != nil {
		t.Fatalf("SetUserPassword: %v", err)
	}
	signed, err := radius.SignAccessRequest(request, []byte(testSecret))
	if err != nil {
		t.Fatalf("SignAccessRequest: %v", err)
	}
	return signed
}

func TestGatewayDeduplicatesReplayAndRejectsTampering(t *testing.T) {
	calls := 0
	handler := func(request *radius.Packet) (*radius.Packet, error) {
		calls++
		userName, ok := request.GetAttribute(radius.AttrUserName)
		if !ok || string(userName.Value) != "alice" {
			return radius.NewPacket(radius.CodeAccessReject, request.Identifier), nil
		}
		password, err := request.UserPassword([]byte(testSecret))
		if err != nil || string(password) != "wonderland" {
			return radius.NewPacket(radius.CodeAccessReject, request.Identifier), nil
		}
		accept := radius.NewPacket(radius.CodeAccessAccept, request.Identifier)
		accept.AddAttribute(radius.Attribute{Type: radius.AttrReplyMessage, Value: []byte("welcome")})
		return accept, nil
	}
	gateway := radius.NewGateway(handler, []byte(testSecret))
	requestBytes := signedAuthRequest(t, 12)

	first, replay, err := gateway.HandlePacket("192.0.2.10", requestBytes)
	if err != nil || replay || calls != 1 {
		t.Fatalf("first HandlePacket: replay=%v err=%v calls=%d", replay, err, calls)
	}
	parsedRequest, err := radius.DecodePacket(requestBytes)
	if err != nil {
		t.Fatal(err)
	}
	if err := radius.VerifyResponse(first, parsedRequest, []byte(testSecret)); err != nil {
		t.Fatalf("gateway response verification: %v", err)
	}

	second, replay, err := gateway.HandlePacket("192.0.2.10:54321", requestBytes)
	if err != nil || !replay || !bytes.Equal(second, first) || calls != 1 {
		t.Fatalf("replay HandlePacket: replay=%v equal=%v err=%v calls=%d",
			replay, bytes.Equal(second, first), err, calls)
	}

	otherClient, replay, err := gateway.HandlePacket("192.0.2.11", requestBytes)
	if err != nil || replay || calls != 2 {
		t.Fatalf("other client should have independent key: replay=%v err=%v calls=%d", replay, err, calls)
	}
	if err := radius.VerifyResponse(otherClient, parsedRequest, []byte(testSecret)); err != nil {
		t.Fatalf("other client response verification: %v", err)
	}

	tampered := cloneBytes(requestBytes)
	tampered[22] ^= 0x01
	if _, _, err := gateway.HandlePacket("192.0.2.10", tampered); !errors.Is(err, radius.ErrMessageAuthenticator) {
		t.Fatalf("tampered gateway request error = %v, want ErrMessageAuthenticator", err)
	}
	if calls != 2 {
		t.Fatalf("tampered request reached handler; calls=%d", calls)
	}

	if _, _, err := gateway.HandlePacket("192.0.2.10", []byte("short")); err == nil {
		t.Fatal("malformed request was accepted by gateway")
	}
}

func TestUDPLoopbackReplayUsesSameResponse(t *testing.T) {
	conn, err := net.ListenPacket("udp", "127.0.0.1:0")
	if err != nil {
		t.Skipf("UDP loopback socket is unavailable in this environment: %v", err)
	}
	defer conn.Close()

	gateway := radius.NewGateway(func(request *radius.Packet) (*radius.Packet, error) {
		return radius.NewPacket(radius.CodeAccessAccept, request.Identifier), nil
	}, []byte(testSecret))

	serverDone := make(chan struct{})
	go func() {
		defer close(serverDone)
		buffer := make([]byte, radius.MaxPacketLength)
		for {
			n, address, readErr := conn.ReadFrom(buffer)
			if readErr != nil {
				return
			}
			packet := cloneBytes(buffer[:n])
			response, _, handleErr := gateway.HandlePacket(radius.ClientIPFromAddr(address), packet)
			if handleErr != nil {
				continue
			}
			if _, writeErr := conn.WriteTo(response, address); writeErr != nil {
				return
			}
		}
	}()

	client, err := net.Dial("udp", conn.LocalAddr().String())
	if err != nil {
		t.Fatalf("Dial: %v", err)
	}
	defer client.Close()

	requestBytes := signedAuthRequest(t, 21)
	readResponse := func() []byte {
		_ = client.SetReadDeadline(time.Now().Add(2 * time.Second))
		buffer := make([]byte, radius.MaxPacketLength)
		n, readErr := client.Read(buffer)
		if readErr != nil {
			t.Fatalf("read UDP response: %v", readErr)
		}
		return cloneBytes(buffer[:n])
	}

	if _, err := client.Write(requestBytes); err != nil {
		t.Fatal(err)
	}
	first := readResponse()
	if _, err := client.Write(requestBytes); err != nil {
		t.Fatal(err)
	}
	second := readResponse()
	if !bytes.Equal(first, second) {
		t.Fatal("UDP replay did not reuse the identical cached response")
	}

	_ = conn.Close()
	<-serverDone
}
