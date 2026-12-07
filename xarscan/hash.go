package xarscan

import (
	"crypto/md5"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"hash"
	"strings"
)

// digestAlg describes a supported checksum algorithm.
type digestAlg struct {
	// style is the canonical XML style attribute value.
	style string
	// headerID is the numeric identifier used in the binary header.
	headerID uint32
	// size is the raw digest length in bytes.
	size int
	// newHash constructs a fresh hash.Hash.
	newHash func() hash.Hash
}

var digestAlgs = map[string]digestAlg{
	"none":    {style: "none", headerID: AlgNone, size: 0, newHash: nil},
	"sha1":    {style: "sha1", headerID: AlgSHA1, size: sha1.Size, newHash: sha1.New},
	"sha-1":   {style: "sha1", headerID: AlgSHA1, size: sha1.Size, newHash: sha1.New},
	"sha_1":   {style: "sha1", headerID: AlgSHA1, size: sha1.Size, newHash: sha1.New},
	"md5":     {style: "md5", headerID: AlgMD5, size: md5.Size, newHash: md5.New},
	"sha256":  {style: "sha256", headerID: AlgSHA256, size: sha256.Size, newHash: sha256.New},
	"sha-256": {style: "sha256", headerID: AlgSHA256, size: sha256.Size, newHash: sha256.New},
	"sha_256": {style: "sha256", headerID: AlgSHA256, size: sha256.Size, newHash: sha256.New},
	"sha512":  {style: "sha512", headerID: AlgSHA512, size: sha512.Size, newHash: sha512.New},
	"sha-512": {style: "sha512", headerID: AlgSHA512, size: sha512.Size, newHash: sha512.New},
	"sha_512": {style: "sha512", headerID: AlgSHA512, size: sha512.Size, newHash: sha512.New},
}

var digestByHeaderID = map[uint32]digestAlg{
	AlgSHA1:   digestAlgs["sha1"],
	AlgMD5:    digestAlgs["md5"],
	AlgSHA256: digestAlgs["sha256"],
	AlgSHA512: digestAlgs["sha512"],
}

// resolveAlg picks the algorithm declared by an XML style attribute, falling
// back to the header algorithm identifier. A false result means neither is
// supported (or the algorithm is explicitly "none").
func resolveAlg(style string, headerID uint32) (digestAlg, bool) {
	if style = strings.ToLower(strings.TrimSpace(style)); style != "" {
		if alg, ok := digestAlgs[style]; ok && alg.newHash != nil {
			return alg, true
		}
	}
	alg, ok := digestByHeaderID[headerID]
	return alg, ok
}

// digestRaw returns the raw digest of b.
func digestRaw(alg digestAlg, b []byte) []byte {
	h := alg.newHash()
	_, _ = h.Write(b)
	return h.Sum(nil)
}
