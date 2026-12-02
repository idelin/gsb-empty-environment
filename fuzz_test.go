package woff2guard

import "testing"

func FuzzInspectWoff2(f *testing.F) {
	f.Add([]byte{}, []byte{})
	f.Add(make([]byte, Woff2HeaderSize), []byte{0xff, 0xff})
	f.Fuzz(func(t *testing.T, woff2, glyf []byte) {
		_ = InspectWoff2(woff2)
		_ = InspectGlyfTransform(glyf, 6)
	})
}
