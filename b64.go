package stirshaken

import "encoding/base64"

func base64RawURLDecode(s string) ([]byte, error) {
	return base64.RawURLEncoding.DecodeString(s)
}

func base64PaddedURLDecode(s string) ([]byte, error) {
	return base64.URLEncoding.DecodeString(s)
}

func base64RawURLEncode(b []byte) string {
	return base64.RawURLEncoding.EncodeToString(b)
}
