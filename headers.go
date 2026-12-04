package tus

import (
	"crypto/md5"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"errors"
	"fmt"
	"hash"
	"mime"
	"net/http"
	"strconv"
	"strings"
)

const (
	headerTusResumable      = "Tus-Resumable"
	headerUploadLength      = "Upload-Length"
	headerUploadDeferLength = "Upload-Defer-Length"
	headerUploadOffset      = "Upload-Offset"
	headerUploadChecksum    = "Upload-Checksum"
	headerUploadMetadata    = "Upload-Metadata"
	headerUploadConcat      = "Upload-Concat"
	headerUploadExpires     = "Upload-Expires"

	contentTypeOffset = "application/offset+octet-stream"

	concatPartial = "partial"
	concatFinal   = "final"
)

var errDuplicateHeader = errors.New("header must not be repeated")

func singleHeader(h http.Header, name string) (string, bool, error) {
	values := h.Values(name)
	switch len(values) {
	case 0:
		return "", false, nil
	case 1:
		return values[0], true, nil
	default:
		return "", true, fmt.Errorf("%w: %s", errDuplicateHeader, name)
	}
}

func requireTusVersion(r *http.Request) error {
	v, ok, err := singleHeader(r.Header, headerTusResumable)
	if err != nil {
		return err
	}
	if !ok {
		return errors.New("missing Tus-Resumable header")
	}
	if strings.TrimSpace(v) != Version {
		return fmt.Errorf("unsupported Tus-Resumable version %q", v)
	}
	return nil
}

func parseNonNegativeInt(value string) (int64, error) {
	if value == "" {
		return 0, errors.New("empty integer header")
	}
	for i := 0; i < len(value); i++ {
		if value[i] < '0' || value[i] > '9' {
			return 0, fmt.Errorf("invalid non-negative integer %q", value)
		}
	}
	n, err := strconv.ParseInt(value, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("invalid integer %q: %w", value, err)
	}
	return n, nil
}

func parseIntegerHeader(h http.Header, name string) (int64, bool, error) {
	value, ok, err := singleHeader(h, name)
	if err != nil || !ok {
		return 0, ok, err
	}
	n, err := parseNonNegativeInt(value)
	if err != nil {
		return 0, true, fmt.Errorf("%s: %w", name, err)
	}
	return n, true, nil
}

func parseDeferLength(h http.Header) (bool, error) {
	value, ok, err := singleHeader(h, headerUploadDeferLength)
	if err != nil || !ok {
		return false, err
	}
	if value != "1" {
		return false, fmt.Errorf("%s must be 1", headerUploadDeferLength)
	}
	return true, nil
}

func decodeBase64(s string) ([]byte, error) {
	if s == "" {
		return []byte{}, nil
	}
	if b, err := base64.StdEncoding.DecodeString(s); err == nil {
		return b, nil
	}
	return base64.RawStdEncoding.DecodeString(s)
}

type metadataPair struct {
	Key   string
	Value string
}

func validateMetadata(raw string) ([]metadataPair, error) {
	if raw == "" {
		return nil, nil
	}
	if raw != strings.TrimSpace(raw) {
		return nil, errors.New("invalid Upload-Metadata whitespace")
	}
	if strings.ContainsAny(raw, "\t\r\n") {
		return nil, errors.New("invalid control character in Upload-Metadata")
	}

	items := strings.Split(raw, ",")
	pairs := make([]metadataPair, 0, len(items))
	for _, item := range items {
		if item == "" {
			return nil, errors.New("empty Upload-Metadata entry")
		}
		key := item
		value := ""
		if i := strings.IndexByte(item, ' '); i >= 0 {
			key = item[:i]
			value = item[i+1:]
			if strings.Contains(value, " ") {
				return nil, errors.New("invalid Upload-Metadata value")
			}
		}
		if key == "" {
			return nil, errors.New("empty Upload-Metadata key")
		}
		for i := 0; i < len(key); i++ {
			c := key[i]
			if c < 0x21 || c > 0x7e || c == ',' {
				return nil, fmt.Errorf("invalid Upload-Metadata key %q", key)
			}
		}
		decoded, err := decodeBase64(value)
		if err != nil {
			return nil, fmt.Errorf("invalid Upload-Metadata base64 value for %q", key)
		}
		pairs = append(pairs, metadataPair{Key: key, Value: string(decoded)})
	}
	return pairs, nil
}

type checksumSpec struct {
	algorithm string
	expected  []byte
}

func parseChecksum(raw string) (*checksumSpec, error) {
	fields := strings.Fields(raw)
	if len(fields) != 2 {
		return nil, errors.New("Upload-Checksum must contain an algorithm and a base64 digest")
	}
	algorithm := fields[0]
	var size int
	switch algorithm {
	case "md5":
		size = md5.Size
	case "sha1":
		size = sha1.Size
	case "sha256":
		size = sha256.Size
	default:
		return nil, fmt.Errorf("unsupported checksum algorithm %q", algorithm)
	}
	expected, err := decodeBase64(fields[1])
	if err != nil {
		return nil, fmt.Errorf("invalid Upload-Checksum base64: %w", err)
	}
	if len(expected) != size {
		return nil, fmt.Errorf("invalid %s digest length %d, want %d", algorithm, len(expected), size)
	}
	return &checksumSpec{algorithm: algorithm, expected: expected}, nil
}

func (c *checksumSpec) newHash() hash.Hash {
	switch c.algorithm {
	case "md5":
		return md5.New()
	case "sha1":
		return sha1.New()
	default:
		return sha256.New()
	}
}

func (c *checksumSpec) matches(digest []byte) bool {
	if len(c.expected) != len(digest) {
		return false
	}
	return subtle.ConstantTimeCompare(c.expected, digest) == 1
}

func isOffsetContentType(raw string) bool {
	mediaType, params, err := mime.ParseMediaType(raw)
	if err != nil {
		return false
	}
	return strings.EqualFold(mediaType, contentTypeOffset) && len(params) == 0
}

func hasOffsetContentType(h http.Header) bool {
	values := h.Values("Content-Type")
	return len(values) == 1 && isOffsetContentType(values[0])
}

func hasRequestBody(r *http.Request) bool {
	if r.ContentLength > 0 {
		return true
	}
	if r.Body == nil || r.Body == http.NoBody {
		return false
	}
	return r.ContentLength != 0
}

type concatSpec struct {
	kind string
	urls []string
}

func parseConcat(h http.Header) (*concatSpec, error) {
	value, ok, err := singleHeader(h, headerUploadConcat)
	if err != nil || !ok {
		return nil, err
	}
	value = strings.TrimSpace(value)
	if value == concatPartial {
		return &concatSpec{kind: concatPartial}, nil
	}
	if !strings.HasPrefix(value, concatFinal+";") {
		return nil, errors.New("invalid Upload-Concat value")
	}
	urls := strings.Fields(strings.TrimSpace(strings.TrimPrefix(value, concatFinal+";")))
	if len(urls) == 0 {
		return nil, errors.New("Upload-Concat final requires at least one upload URL")
	}
	return &concatSpec{kind: concatFinal, urls: urls}, nil
}
