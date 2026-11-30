package vexlink

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"sort"
)

// MarshalJSON renders Hex as a lowercase hexadecimal JSON string.
func (h Hex) MarshalJSON() ([]byte, error) {
	return json.Marshal(hex.EncodeToString(h))
}

// UnmarshalJSON accepts a lowercase hexadecimal JSON string.
func (h *Hex) UnmarshalJSON(data []byte) error {
	var s string
	if err := json.Unmarshal(data, &s); err != nil {
		return err
	}
	if s == "" {
		*h = nil
		return nil
	}
	raw, err := hex.DecodeString(s)
	if err != nil {
		return fmt.Errorf("hex decode: %w", err)
	}
	*h = Hex(raw)
	return nil
}

func (h Hex) String() string {
	return hex.EncodeToString(h)
}

// Equal reports whether two digests are byte-identical.
func (h Hex) Equal(other Hex) bool {
	return bytes.Equal(h, other)
}

func hexKey(h Hex) string {
	return hex.EncodeToString(h)
}

func decodeHex(value string) (Hex, error) {
	raw, err := hex.DecodeString(value)
	if err != nil {
		return nil, err
	}
	return Hex(raw), nil
}

// CanonicalJSON serialises a value into deterministic JSON: object keys are
// sorted lexicographically and no insignificant whitespace is emitted. The
// exact bytes are the signing input for every envelope.
func CanonicalJSON(v any) ([]byte, error) {
	raw, err := json.Marshal(v)
	if err != nil {
		return nil, err
	}
	var generic any
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	if err := dec.Decode(&generic); err != nil {
		return nil, err
	}
	var buf bytes.Buffer
	if err := encodeCanonical(&buf, generic); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}

func encodeCanonical(buf *bytes.Buffer, v any) error {
	switch t := v.(type) {
	case nil:
		buf.WriteString("null")
	case string:
		b, err := json.Marshal(t)
		if err != nil {
			return err
		}
		buf.Write(b)
	case bool:
		if t {
			buf.WriteString("true")
		} else {
			buf.WriteString("false")
		}
	case json.Number:
		buf.WriteString(t.String())
	case []any:
		buf.WriteByte('[')
		for i, item := range t {
			if i > 0 {
				buf.WriteByte(',')
			}
			if err := encodeCanonical(buf, item); err != nil {
				return err
			}
		}
		buf.WriteByte(']')
	case map[string]any:
		keys := make([]string, 0, len(t))
		for k := range t {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		buf.WriteByte('{')
		for i, k := range keys {
			if i > 0 {
				buf.WriteByte(',')
			}
			kb, err := json.Marshal(k)
			if err != nil {
				return err
			}
			buf.Write(kb)
			buf.WriteByte(':')
			if err := encodeCanonical(buf, t[k]); err != nil {
				return err
			}
		}
		buf.WriteByte('}')
	default:
		return fmt.Errorf("canonical: unsupported type %T", v)
	}
	return nil
}

// Digest returns the SHA-256 digest of the canonical encoding of v.
func Digest(v any) (Hex, error) {
	b, err := CanonicalJSON(v)
	if err != nil {
		return nil, err
	}
	sum := sha256.Sum256(b)
	return Hex(sum[:]), nil
}

// IDDigest derives the stable content digest of an ObjectID. Matching marked
// objects always compares the full identity, never a symbol name.
func (o ObjectID) IDDigest() Hex {
	d, err := Digest(o)
	if err != nil {
		panic(err)
	}
	return d
}

// Key returns a map-compatible stable key for the identity.
func (o ObjectID) Key() string {
	return hexKey(o.IDDigest())
}
