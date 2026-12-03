package sbomguard

import (
	"encoding/hex"
	"fmt"
	"strings"
)

type hashSpec struct {
	Length int
	Weak   bool
}

var hashSpecs = map[string]hashSpec{
	"md5":        {Length: 32, Weak: true},
	"sha1":       {Length: 40, Weak: true},
	"sha224":     {Length: 56},
	"sha256":     {Length: 64},
	"sha384":     {Length: 96},
	"sha512":     {Length: 128},
	"sha3224":    {Length: 56},
	"sha3256":    {Length: 64},
	"sha3384":    {Length: 96},
	"sha3512":    {Length: 128},
	"sha512224":  {Length: 56},
	"sha512256":  {Length: 64},
	"blake2b256": {Length: 64},
	"blake2b384": {Length: 96},
	"blake2b512": {Length: 128},
	"blake3":     {Length: 64},
	"adler32":    {Length: 8, Weak: true},
	"crc32":      {Length: 8, Weak: true},
}

func normalizeHashAlgorithm(algorithm string) string {
	value := strings.ToLower(strings.TrimSpace(algorithm))
	replacer := strings.NewReplacer("-", "", "_", "", " ", "")
	return replacer.Replace(value)
}

func validateChecksum(check checksumValue, componentID string, policy effectivePolicy, report *Report) {
	if check.Algorithm == "" || check.Value == "" {
		addFinding(report, CodeHashMalformed, SeverityError, check.Path, componentID,
			"checksum requires both algorithm and value", check.Algorithm)
		return
	}
	normalized := normalizeHashAlgorithm(check.Algorithm)
	spec, known := hashSpecs[normalized]
	if !known {
		addFinding(report, CodeHashAlgorithm, SeverityError, check.Path+"/algorithm", componentID,
			fmt.Sprintf("unsupported checksum algorithm %q", check.Algorithm), check.Algorithm)
		return
	}
	if spec.Weak && !policy.allowWeakHashes {
		addFinding(report, CodeHashWeak, SeverityError, check.Path+"/algorithm", componentID,
			fmt.Sprintf("weak checksum algorithm %q is not permitted", check.Algorithm), check.Algorithm)
	}
	if !policy.hashAlgorithms[normalized] {
		addFinding(report, CodeHashAlgorithm, SeverityError, check.Path+"/algorithm", componentID,
			fmt.Sprintf("checksum algorithm %q is not allowed by policy", check.Algorithm), check.Algorithm)
		return
	}
	if len(check.Value) != spec.Length {
		addFinding(report, CodeHashLength, SeverityError, check.Path+"/value", componentID,
			fmt.Sprintf("checksum for %s must be %d hex characters, got %d", check.Algorithm, spec.Length, len(check.Value)),
			fmt.Sprintf("%d bytes", len(check.Value)))
		return
	}
	if _, err := hex.DecodeString(check.Value); err != nil {
		addFinding(report, CodeHashHex, SeverityError, check.Path+"/value", componentID,
			"checksum value is not valid hexadecimal", check.Value)
		return
	}
	if strings.Trim(check.Value, "0") == "" {
		addFinding(report, CodeHashAllZero, SeverityError, check.Path+"/value", componentID,
			"checksum is an all-zero placeholder rather than a real digest", check.Value)
	}
}
