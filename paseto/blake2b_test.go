package paseto

import (
	"encoding/hex"
	"testing"
)

// Official RFC 7693 known-answer values for BLAKE2b-512.
func TestBlake2bRFC7693Vectors(t *testing.T) {
	cases := []struct {
		name string
		size int
		key  string
		in   string
		want string
	}{
		{
			name: "empty unkeyed",
			size: 64,
			in:   "",
			want: "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce",
		},
		{
			name: "abc unkeyed",
			size: 64,
			in:   "abc",
			want: "ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923",
		},
		{
			// RFC 7693 Appendix E keyed hash of the empty message.
			name: "keyed empty Appendix E",
			size: 64,
			key:  "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f",
			in:   "",
			want: "10ebb67700b1868efb4417987acf4690ae9d972fb7a590c2f02871799aaa4786b5e996e8f0f4eb981fc214b005f42d2ff4233499391653df7aefcbc13fc51568",
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			in := []byte(tc.in)
			var got []byte
			if tc.key == "" {
				got = blake2bSum(tc.size, in)
			} else {
				key, err := hex.DecodeString(tc.key)
				if err != nil {
					t.Fatal(err)
				}
				got = blake2bMAC(tc.size, key, in)
			}
			if hex.EncodeToString(got) != tc.want {
				t.Fatalf("BLAKE2b mismatch\ngot:  %s\nwant: %s", hex.EncodeToString(got), tc.want)
			}
		})
	}
}

// TestBlake2bStreamingConsistency ensures chunked feeds through the buffering
// path produce the identical digest to a one-shot write, across the 128-byte
// block boundary and for padded-key keyed hashes.
func TestBlake2bStreamingConsistency(t *testing.T) {
	data := make([]byte, 500)
	for i := range data {
		data[i] = byte((i*7 + 3) % 251)
	}
	keys := [][]byte{
		nil,
		[]byte("short-secret"),
		bytesFromHex(t, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f303132333435363738393a3b3c3d3e3f"),
	}
	chunkSizes := []int{1, 7, 63, 64, 65, 127, 128, 129, 200}
	for ki, key := range keys {
		var oneShot []byte
		if key == nil {
			oneShot = blake2bSum(32, data)
		} else {
			oneShot = blake2bMAC(32, key, data)
		}
		for _, chunk := range chunkSizes {
			h, err := newBlake2b(32, key)
			if err != nil {
				t.Fatal(err)
			}
			rest := data
			for len(rest) > 0 {
				n := chunk
				if n > len(rest) {
					n = len(rest)
				}
				h.write(rest[:n])
				rest = rest[n:]
			}
			if got := h.sum(); hex.EncodeToString(got) != hex.EncodeToString(oneShot) {
				t.Fatalf("key[%d] chunk=%d streaming mismatch", ki, chunk)
			}
		}
	}
}

// TestBlake2bBoundaryLengths covers exact multiples and +/-1 of the block.
func TestBlake2bBoundaryLengths(t *testing.T) {
	for _, n := range []int{0, 1, 127, 128, 129, 255, 256, 257, 1024} {
		buf := make([]byte, n)
		for i := range buf {
			buf[i] = byte(i % 251)
		}
		// Two independent state objects must agree for the same input.
		got1 := blake2bSum(32, buf)
		got2 := blake2bSum(32, buf)
		if hex.EncodeToString(got1) != hex.EncodeToString(got2) {
			t.Fatalf("n=%d nondeterministic output", n)
		}
		if len(got1) != 32 {
			t.Fatalf("n=%d wrong digest size %d", n, len(got1))
		}
	}
}

func TestBlake2bRejectsBadParameters(t *testing.T) {
	if _, err := newBlake2b(0, nil); err == nil {
		t.Fatal("expected error for zero digest size")
	}
	if _, err := newBlake2b(65, nil); err == nil {
		t.Fatal("expected error for oversized digest")
	}
	if _, err := newBlake2b(32, make([]byte, 65)); err == nil {
		t.Fatal("expected error for oversized key")
	}
}

func bytesFromHex(t *testing.T, s string) []byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil {
		t.Fatal(err)
	}
	return b
}
