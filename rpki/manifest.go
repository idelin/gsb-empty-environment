package rpki

import (
	"crypto/sha256"
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"math/big"
	"os"
	"path/filepath"
	"strings"
	"time"
)

// Manifest validation errors.
var (
	ErrManifestContentType = errors.New("rpki: signed object is not a Manifest")
	ErrManifestVersion     = errors.New("rpki: Manifest version must be 0")
	ErrManifestNumber      = errors.New("rpki: invalid manifestNumber")
	ErrManifestTimeWindow  = errors.New("rpki: Manifest time window is invalid or expired")
	ErrManifestHashAlg     = errors.New("rpki: Manifest fileHashAlg must be SHA-256")
	ErrUnsafeFileName      = errors.New("rpki: Manifest fileList contains an unsafe file name")
	ErrDuplicateFileName   = errors.New("rpki: Manifest fileList contains duplicate file names")
	ErrFileMissing         = errors.New("rpki: Manifest references a missing file")
	ErrFileHashMismatch    = errors.New("rpki: repository file hash does not match Manifest")
	ErrManifestRollback    = errors.New("rpki: Manifest rollback detected")
)

// ManifestFileAndHash is one entry of a Manifest fileList (RFC 9286 §4.2.1).
type ManifestFileAndHash struct {
	File asn1.RawValue
	Hash asn1.BitString
}

// manifestASN1 maps FileAndHash ::= SEQUENCE { file IA5String, hash BIT STRING }.
type manifestASN1 struct {
	Version        int `asn1:"implicit,tag:0"`
	ManifestNumber *big.Int
	ThisUpdate     time.Time
	NextUpdate     time.Time `asn1:"optional"`
	FileHashAlg    algorithmIdentifier
	FileList       []ManifestFileAndHash
}

// ManifestEntry exposes one validated fileList entry.
type ManifestEntry struct {
	Name string
	Hash []byte
}

// Manifest is the parsed and policy-validated RPKI Manifest payload.
type Manifest struct {
	ManifestNumber *big.Int
	ThisUpdate     time.Time
	NextUpdate     time.Time
	Entries        []ManifestEntry
	EE             *x509.Certificate
}

// ManifestState captures the anti-rollback state persisted by the relying
// party after accepting a Manifest.
type ManifestState struct {
	ManifestNumber *big.Int
	ThisUpdate     time.Time
}

func parseManifest(eContent []byte) (*manifestASN1, []ManifestEntry, error) {
	if err := strictDERWalk(eContent); err != nil {
		return nil, nil, err
	}
	var mft manifestASN1
	if rest, err := asn1.Unmarshal(eContent, &mft); err != nil {
		return nil, nil, err
	} else if len(rest) != 0 {
		return nil, nil, ErrNonDER
	}
	if mft.Version != 0 {
		return nil, nil, ErrManifestVersion
	}
	if mft.ManifestNumber == nil || mft.ManifestNumber.Sign() < 0 {
		return nil, nil, ErrManifestNumber
	}
	if mft.ThisUpdate.IsZero() {
		return nil, nil, ErrManifestTimeWindow
	}
	if !mft.NextUpdate.IsZero() && !mft.NextUpdate.After(mft.ThisUpdate) {
		return nil, nil, ErrManifestTimeWindow
	}
	if !isSHA256(mft.FileHashAlg) {
		return nil, nil, ErrManifestHashAlg
	}

	entries := make([]ManifestEntry, 0, len(mft.FileList))
	seen := make(map[string]struct{})
	for _, item := range mft.FileList {
		if item.File.Class != 0 || item.File.Tag != tagIA5String {
			return nil, nil, errors.New("rpki: Manifest file name must be an IA5String")
		}
		name := string(item.File.Bytes)
		if !isSafeManifestName(name) {
			return nil, nil, ErrUnsafeFileName
		}
		if _, exists := seen[name]; exists {
			return nil, nil, ErrDuplicateFileName
		}
		seen[name] = struct{}{}
		if err := checkBitStringCanonical(item.Hash); err != nil {
			return nil, nil, err
		}
		if item.Hash.BitLength != sha256.Size*8 {
			return nil, nil, errors.New("rpki: Manifest file hash must be exactly SHA-256")
		}
		entries = append(entries, ManifestEntry{Name: name, Hash: append([]byte(nil), item.Hash.Bytes...)})
	}
	return &mft, entries, nil
}

// isSafeManifestName rejects path separators, traversal components and any
// name that is not a plain repository file name (RFC 9286 local file naming).
func isSafeManifestName(name string) bool {
	if name == "" || name == "." || name == ".." {
		return false
	}
	if strings.ContainsAny(name, `/\`) {
		return false
	}
	if strings.Contains(name, "..") {
		return false
	}
	if name != filepath.Base(name) {
		return false
	}
	return true
}

// VerifyManifest validates a signed .mft object: the CMS shell is verified
// against parentCA, the Manifest payload is policy checked, anti-rollback
// rules are applied against previous (nil on first fetch), and every listed
// file in repoDir must exist with an exact SHA-256 match. Any missing or
// mismatched file fails the whole Manifest (Fail-Closed, RFC 9286).
func (v *Validator) VerifyManifest(signedMFT []byte, parentCA *x509.Certificate, repoDir string, previous *ManifestState) (*Manifest, *ManifestState, error) {
	obj, err := v.VerifySignedObject(signedMFT, parentCA)
	if err != nil {
		return nil, nil, err
	}
	if !obj.ContentType.Equal(oidManifest) {
		return nil, nil, ErrManifestContentType
	}

	raw, entries, err := parseManifest(obj.EContent)
	if err != nil {
		return nil, nil, err
	}

	if previous != nil && previous.ManifestNumber != nil {
		if raw.ManifestNumber.Cmp(previous.ManifestNumber) <= 0 {
			return nil, nil, ErrManifestRollback
		}
		if raw.ThisUpdate.Before(previous.ThisUpdate) {
			return nil, nil, ErrManifestRollback
		}
	}

	now := v.now()
	if now.Before(raw.ThisUpdate) {
		return nil, nil, ErrManifestTimeWindow
	}
	if !raw.NextUpdate.IsZero() && now.After(raw.NextUpdate) {
		return nil, nil, ErrManifestTimeWindow
	}

	for _, entry := range entries {
		path := filepath.Join(repoDir, entry.Name)
		clean := filepath.Clean(path)
		if !isWithinDir(clean, filepath.Clean(repoDir)) {
			return nil, nil, ErrUnsafeFileName
		}
		data, readErr := os.ReadFile(clean)
		if readErr != nil {
			if os.IsNotExist(readErr) {
				return nil, nil, ErrFileMissing
			}
			return nil, nil, readErr
		}
		sum := sha256.Sum256(data)
		if string(sum[:]) != string(entry.Hash) {
			return nil, nil, ErrFileHashMismatch
		}
	}

	mft := &Manifest{
		ManifestNumber: raw.ManifestNumber,
		ThisUpdate:     raw.ThisUpdate,
		NextUpdate:     raw.NextUpdate,
		Entries:        entries,
		EE:             obj.EE,
	}
	state := &ManifestState{
		ManifestNumber: new(big.Int).Set(raw.ManifestNumber),
		ThisUpdate:     raw.ThisUpdate,
	}
	return mft, state, nil
}

func isWithinDir(path, dir string) bool {
	rel, err := filepath.Rel(dir, path)
	if err != nil {
		return false
	}
	return rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)) && !filepath.IsAbs(rel)
}
