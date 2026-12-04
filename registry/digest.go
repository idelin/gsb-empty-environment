package registry

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"strings"
)

// Digest is a content-addressed OCI digest. This package supports the
// SHA-256 algorithm required by OCI image and distribution specifications.
type Digest string

const SHA256Algorithm = "sha256"

// NewSHA256Digest returns the canonical SHA-256 digest for data.
func NewSHA256Digest(data []byte) Digest {
	sum := sha256.Sum256(data)
	return Digest(SHA256Algorithm + ":" + hex.EncodeToString(sum[:]))
}

// ParseDigest validates and converts a digest string.
func ParseDigest(value string) (Digest, error) {
	digest := Digest(value)
	if err := digest.Validate(); err != nil {
		return "", err
	}
	return digest, nil
}

// Validate checks the supported algorithm and encoded length.
func (d Digest) Validate() error {
	value := string(d)
	algorithm, encoded, found := strings.Cut(value, ":")
	if !found || algorithm != SHA256Algorithm {
		return fmt.Errorf("%w: %q: expected sha256:<64 hex characters>", ErrInvalidDigest, value)
	}
	if len(encoded) != hex.EncodedLen(sha256.Size) {
		return fmt.Errorf("%w: %q: invalid SHA-256 encoded length", ErrInvalidDigest, value)
	}
	if _, err := hex.DecodeString(encoded); err != nil {
		return fmt.Errorf("%w: %q: %v", ErrInvalidDigest, value, err)
	}
	return nil
}

// Algorithm returns the digest algorithm, for example sha256.
func (d Digest) Algorithm() string {
	algorithm, _, _ := strings.Cut(string(d), ":")
	return algorithm
}

// Encoded returns the algorithm-specific encoded digest.
func (d Digest) Encoded() string {
	_, encoded, _ := strings.Cut(string(d), ":")
	return encoded
}

// FallbackTag returns the OCI Distribution v1.1 referrers fallback tag:
// the digest colon is replaced by a hyphen, for example
// sha256:ab12... becomes sha256-ab12....
func (d Digest) FallbackTag() string {
	return d.Algorithm() + "-" + d.Encoded()
}

// String implements fmt.Stringer.
func (d Digest) String() string {
	return string(d)
}

// VerifyDigest verifies that data has the given digest.
func VerifyDigest(digest Digest, data []byte) error {
	if err := digest.Validate(); err != nil {
		return err
	}
	actual := NewSHA256Digest(data)
	if actual != digest {
		return fmt.Errorf("%w: expected %s, computed %s", ErrDigestMismatch, digest, actual)
	}
	return nil
}

// ValidateTag validates an OCI tag reference.
func ValidateTag(tag string) error {
	if tag == "" || len(tag) > 128 {
		return fmt.Errorf("%w: tag length must be 1..128", ErrInvalidTag)
	}
	first := tag[0]
	if !(first >= 'a' && first <= 'z' || first >= 'A' && first <= 'Z' || first >= '0' && first <= '9' || first == '_') {
		return fmt.Errorf("%w: %q must start with a letter, digit, or underscore", ErrInvalidTag, tag)
	}
	for i := 1; i < len(tag); i++ {
		ch := tag[i]
		if ch >= 'a' && ch <= 'z' || ch >= 'A' && ch <= 'Z' || ch >= '0' && ch <= '9' || ch == '_' || ch == '.' || ch == '-' {
			continue
		}
		return fmt.Errorf("%w: %q contains invalid character %q", ErrInvalidTag, tag, ch)
	}
	return nil
}

// ValidateRepositoryName validates a slash-separated OCI repository name.
func ValidateRepositoryName(name string) error {
	if name == "" || len(name) > 255 {
		return fmt.Errorf("%w: repository name length must be 1..255", ErrInvalidRepositoryName)
	}
	if strings.HasPrefix(name, "/") || strings.HasSuffix(name, "/") || strings.Contains(name, "//") {
		return fmt.Errorf("%w: %q has an empty path component", ErrInvalidRepositoryName, name)
	}
	for _, component := range strings.Split(name, "/") {
		if len(component) == 0 || len(component) > 64 {
			return fmt.Errorf("%w: path component %q has invalid length", ErrInvalidRepositoryName, component)
		}
		first := component[0]
		last := component[len(component)-1]
		if !isLowerAlphanumeric(first) || !isLowerAlphanumeric(last) {
			return fmt.Errorf("%w: path component %q must begin and end with a lowercase letter or digit", ErrInvalidRepositoryName, component)
		}
		for i := 0; i < len(component); i++ {
			ch := component[i]
			if isLowerAlphanumeric(ch) || ch == '.' || ch == '_' || ch == '-' {
				continue
			}
			return fmt.Errorf("%w: component %q contains invalid character %q", ErrInvalidRepositoryName, component, ch)
		}
	}
	return nil
}

func isLowerAlphanumeric(ch byte) bool {
	return ch >= 'a' && ch <= 'z' || ch >= '0' && ch <= '9'
}
