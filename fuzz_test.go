package openpgp

import "testing"

func FuzzDecodePackets(f *testing.F) {
	f.Add([]byte{0xc0 | byte(TagLiteralData), 0})
	f.Add([]byte{0xc0 | byte(TagLiteralData), 0xe2, 1, 2, 3, 4, 0x02, 5, 6})
	f.Add([]byte{0x80 | byte(TagSignature)<<2 | 1, 0, 0})
	f.Fuzz(func(t *testing.T, data []byte) {
		_, _ = DecodePackets(data)
	})
}

func FuzzParseSignatureBody(f *testing.F) {
	key := makeTestKey(f, 31, testKeyTime, PubKeyAlgoEd25519)
	f.Add(makeDataSignature(f, key, []byte("seed"), testSigTime, signatureOptions{}))
	f.Fuzz(func(t *testing.T, body []byte) {
		_, _ = ParseSignatureBody(body)
	})
}
