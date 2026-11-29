package rpki

import (
	"crypto/sha256"
	"errors"
	"fmt"
	"io/fs"
	"math/big"
	"strings"
	"time"
)

// Sentinel errors for manifest parsing and file verification.
var (
	ErrManifestVersion    = errors.New("rpki: manifest version must be 0")
	ErrManifestNumber     = errors.New("rpki: invalid manifestNumber")
	ErrManifestTimeWindow = errors.New("rpki: invalid manifest thisUpdate/nextUpdate window")
	ErrHashAlgorithm      = errors.New("rpki: manifest fileHashAlg must be SHA-256 with absent parameters")
	ErrUnsafeFileName     = errors.New("rpki: manifest file name contains path separator or '..'")
	ErrDuplicateFileName  = errors.New("rpki: manifest contains duplicate file names")
	ErrFileMissing        = errors.New("rpki: manifest-listed file is missing from the repository")
	ErrFileHashMismatch   = errors.New("rpki: repository file hash does not match manifest")
	ErrUnexpectedFile     = errors.New("rpki: repository contains a file not listed on the manifest")
)

// FileAndHash is one entry of the RPKI Manifest fileList (RFC 9286 section 2).
type FileAndHash struct {
	// Name is the IA5String file name, guaranteed to be a single path
	// component (no separators and no "..").
	Name string
	// Hash is the SHA-256 value carried in the BIT STRING (32 octets).
	Hash []byte
}

// Manifest is a parsed id-rpkiManifest eContent.
type Manifest struct {
	// ManifestNumber is the non-negative, monotonic sequence number.
	ManifestNumber *big.Int
	// ThisUpdate is the issuance time (GeneralizedTime, GMT).
	ThisUpdate time.Time
	// NextUpdate is the expiry time (GeneralizedTime, GMT).
	NextUpdate time.Time
	// FileList holds the manifest entries in DER order.
	FileList []FileAndHash
}

// ParseManifest strictly decodes a DER Manifest eContent per RFC 9286.
func ParseManifest(eContent []byte) (*Manifest, error) {
	outer, err := parseTLV(eContent)
	if err != nil {
		return nil, err
	}
	if err := expectUniversal(outer, tagSequence, true); err != nil {
		return nil, err
	}
	children, err := parseChildren(outer.value)
	if err != nil {
		return nil, err
	}
	if len(children) != 6 {
		return nil, fmt.Errorf("rpki: Manifest must contain 6 fields, got %d", len(children))
	}

	m := &Manifest{}

	// version [0] IMPLICIT INTEGER DEFAULT 0: when present it must equal 0.
	if children[0].isContext(0, false) {
		version, err := parseDERInteger(children[0].value)
		if err != nil {
			return nil, err
		}
		if version.Sign() != 0 {
			return nil, ErrManifestVersion
		}
	} else {
		return nil, fmt.Errorf("%w: expected [0] IMPLICIT version field", ErrManifestVersion)
	}

	// manifestNumber INTEGER, non-negative.
	if err := expectUniversal(children[1], tagInteger, false); err != nil {
		return nil, err
	}
	number, err := parseNonNegativeInteger(children[1].value)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrManifestNumber, err)
	}
	m.ManifestNumber = number

	// thisUpdate GeneralizedTime.
	thisUpdate, err := parseGeneralizedTime(children[2])
	if err != nil {
		return nil, err
	}
	m.ThisUpdate = thisUpdate

	// nextUpdate GeneralizedTime, strictly after thisUpdate.
	nextUpdate, err := parseGeneralizedTime(children[3])
	if err != nil {
		return nil, err
	}
	if !nextUpdate.After(thisUpdate) {
		return nil, ErrManifestTimeWindow
	}
	m.NextUpdate = nextUpdate

	// fileHashAlg AlgorithmIdentifier: SHA-256, absent parameters.
	if err := expectAlgorithmID(children[4], oidSHA256); err != nil {
		return nil, ErrHashAlgorithm
	}

	// fileList [1] IMPLICIT SEQUENCE OF FileAndHash.
	if err := expectContext(children[5], 1, true); err != nil {
		return nil, err
	}
	entries, err := parseChildren(children[5].value)
	if err != nil {
		return nil, err
	}

	seen := make(map[string]bool, len(entries))
	for _, entry := range entries {
		if err := expectUniversal(entry, tagSequence, true); err != nil {
			return nil, err
		}
		parts, err := parseChildren(entry.value)
		if err != nil {
			return nil, err
		}
		if len(parts) != 2 {
			return nil, errors.New("rpki: FileAndHash must contain a file name and a hash")
		}
		name, err := parseIA5String(parts[0])
		if err != nil {
			return nil, err
		}
		if err := validateManifestFileName(name); err != nil {
			return nil, err
		}
		if seen[name] {
			return nil, fmt.Errorf("%w: %q", ErrDuplicateFileName, name)
		}
		seen[name] = true

		unusedBits, hash, err := parseBitString(parts[1])
		if err != nil {
			return nil, err
		}
		if unusedBits != 0 || len(hash) != sha256.Size {
			return nil, fmt.Errorf("rpki: hash for %q must be a %d-octet SHA-256 BIT STRING with zero unused bits", name, sha256.Size)
		}
		m.FileList = append(m.FileList, FileAndHash{Name: name, Hash: append([]byte(nil), hash...)})
	}
	return m, nil
}

// validateManifestFileName rejects path traversal and separator characters.
func validateManifestFileName(name string) error {
	if name == "" {
		return fmt.Errorf("%w: empty file name", ErrUnsafeFileName)
	}
	if strings.ContainsAny(name, `/\`) {
		return fmt.Errorf("%w: %q contains a path separator", ErrUnsafeFileName, name)
	}
	if name == ".." || strings.Contains(name, "..") {
		return fmt.Errorf("%w: %q contains '..'", ErrUnsafeFileName, name)
	}
	if name == "." {
		return fmt.Errorf("%w: %q is not a regular file name", ErrUnsafeFileName, name)
	}
	return nil
}

// FileVerifyOptions controls VerifyFiles behavior.
type FileVerifyOptions struct {
	// RejectExtras turns files present in the repository but absent from
	// the manifest into an error (strict repository convergence).
	RejectExtras bool
}

// FileCheckError describes one repository/manifest divergence.
type FileCheckError struct {
	// Kind is one of ErrFileMissing, ErrFileHashMismatch or ErrUnexpectedFile.
	Kind error
	// Name is the manifest file name involved.
	Name string
}

func (e FileCheckError) Error() string {
	return fmt.Sprintf("%v: %q", e.Kind, e.Name)
}

// FileCheckReport aggregates every divergence found by VerifyFiles.
type FileCheckReport struct {
	Problems []FileCheckError
}

func (r *FileCheckReport) Error() string {
	if len(r.Problems) == 0 {
		return ""
	}
	names := make([]string, 0, len(r.Problems))
	for _, p := range r.Problems {
		names = append(names, p.Error())
	}
	return "rpki: manifest file verification failed: " + strings.Join(names, "; ")
}

// VerifyFiles checks every manifest entry against the files in repository.
// A non-nil error is always a *FileCheckReport listing every missing,
// tampered or (with RejectExtras) unexpected file.
func (m *Manifest) VerifyFiles(repository fs.FS, opts FileVerifyOptions) error {
	report := &FileCheckReport{}
	onDisk := make(map[string][]byte)

	walkErr := fs.WalkDir(repository, ".", func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() {
			return nil
		}
		data, err := fs.ReadFile(repository, path)
		if err != nil {
			return err
		}
		onDisk[path] = data
		return nil
	})
	if walkErr != nil {
		return walkErr
	}

	for _, entry := range m.FileList {
		data, ok := onDisk[entry.Name]
		if !ok {
			report.Problems = append(report.Problems, FileCheckError{Kind: ErrFileMissing, Name: entry.Name})
			continue
		}
		sum := sha256.Sum256(data)
		if !equalBytes(sum[:], entry.Hash) {
			report.Problems = append(report.Problems, FileCheckError{Kind: ErrFileHashMismatch, Name: entry.Name})
		}
		delete(onDisk, entry.Name)
	}

	if opts.RejectExtras {
		for name := range onDisk {
			report.Problems = append(report.Problems, FileCheckError{Kind: ErrUnexpectedFile, Name: name})
		}
	}
	if len(report.Problems) > 0 {
		return report
	}
	return nil
}
