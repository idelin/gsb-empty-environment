package rpki

import (
	"errors"
	"io/fs"
	"math/big"
	"testing"
	"testing/fstest"
	"time"
)

func TestParseManifestHappyPath(t *testing.T) {
	repo, files := sampleFiles()
	this := time.Date(2026, 11, 30, 8, 0, 0, 0, time.UTC)
	next := this.Add(24 * time.Hour)
	raw := buildManifestEContent(manifestBuildOptions{
		number:     big.NewInt(42),
		thisUpdate: this,
		nextUpdate: next,
		files:      files,
	})

	m, err := ParseManifest(raw)
	if err != nil {
		t.Fatalf("ParseManifest: %v", err)
	}
	if m.ManifestNumber.Cmp(big.NewInt(42)) != 0 {
		t.Fatalf("number = %s", m.ManifestNumber)
	}
	if !m.ThisUpdate.Equal(this) || !m.NextUpdate.Equal(next) {
		t.Fatalf("time window = %v..%v", m.ThisUpdate, m.NextUpdate)
	}
	if len(m.FileList) != len(repo) {
		t.Fatalf("file list length = %d", len(m.FileList))
	}
	for _, entry := range m.FileList {
		if !equalBytes(entry.Hash, sha256Of(repo[entry.Name])) {
			t.Fatalf("hash round trip failed for %q", entry.Name)
		}
	}
}

func TestParseManifestLargeNumber(t *testing.T) {
	huge := new(big.Int).SetBytes([]byte{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a})
	raw := buildManifestEContent(manifestBuildOptions{number: huge})
	m, err := ParseManifest(raw)
	if err != nil {
		t.Fatalf("large manifestNumber: %v", err)
	}
	if m.ManifestNumber.Cmp(huge) != 0 {
		t.Fatalf("large number round trip: got %s", m.ManifestNumber)
	}
}

func TestParseManifestRejectsBadFields(t *testing.T) {
	base := func() manifestBuildOptions {
		_, files := sampleFiles()
		return manifestBuildOptions{
			number:     big.NewInt(1),
			thisUpdate: time.Date(2026, 11, 30, 8, 0, 0, 0, time.UTC),
			nextUpdate: time.Date(2026, 12, 1, 8, 0, 0, 0, time.UTC),
			files:      files,
		}
	}

	t.Run("negative version", func(t *testing.T) {
		opts := base()
		opts.versionBytes = derContext(0, false, derInteger(big.NewInt(-1))[2:])
		if _, err := ParseManifest(buildManifestEContent(opts)); !errors.Is(err, ErrManifestVersion) {
			t.Fatalf("want ErrManifestVersion, got %v", err)
		}
	})

	t.Run("negative manifest number", func(t *testing.T) {
		opts := base()
		opts.number = big.NewInt(-7)
		if _, err := ParseManifest(buildManifestEContent(opts)); err == nil {
			t.Fatal("negative manifestNumber accepted")
		} else if !errors.Is(err, ErrManifestNumber) && !errors.Is(err, ErrDER) {
			t.Fatalf("want ErrManifestNumber/ErrDER, got %v", err)
		}
	})

	t.Run("next update before this update", func(t *testing.T) {
		opts := base()
		opts.nextUpdate = opts.thisUpdate.Add(-time.Hour)
		if _, err := ParseManifest(buildManifestEContent(opts)); !errors.Is(err, ErrManifestTimeWindow) {
			t.Fatalf("want ErrManifestTimeWindow, got %v", err)
		}
	})

	t.Run("non SHA-256 hash algorithm", func(t *testing.T) {
		opts := base()
		opts.hashAlg = derSequence(derOID(oidRSAEncryption))
		if _, err := ParseManifest(buildManifestEContent(opts)); !errors.Is(err, ErrHashAlgorithm) {
			t.Fatalf("want ErrHashAlgorithm, got %v", err)
		}
	})

	t.Run("hash algorithm with NULL params", func(t *testing.T) {
		opts := base()
		opts.hashAlg = derSequence(derOID(oidSHA256), derTLV(tagNull, nil))
		if _, err := ParseManifest(buildManifestEContent(opts)); !errors.Is(err, ErrHashAlgorithm) {
			t.Fatalf("want ErrHashAlgorithm, got %v", err)
		}
	})

	t.Run("fractional GeneralizedTime", func(t *testing.T) {
		opts := base()
		raw := buildManifestEContent(opts)
		// Replace the thisUpdate TLV (third child) with a fractional one.
		outer, err := parseTLV(raw)
		if err != nil {
			t.Fatal(err)
		}
		kids, err := parseChildren(outer.value)
		if err != nil {
			t.Fatal(err)
		}
		bad := derGeneralizedTime("20261130080000.5Z")
		badNode, perr := parseTLV(bad)
		if perr != nil {
			t.Fatal(perr)
		}
		kids[2] = badNode
		rawKids := make([][]byte, len(kids))
		for i, kid := range kids {
			rawKids[i] = kid.raw
		}
		mutated := derSequence(derConcat(rawKids...))
		if _, err := ParseManifest(mutated); !errors.Is(err, ErrDER) {
			t.Fatalf("want ErrDER, got %v", err)
		}
	})
}

func TestParseManifestRejectsUnsafeAndDuplicateNames(t *testing.T) {
	hash := sha256Of([]byte("x"))

	unsafeNames := []string{"../escape.cer", "a/b.cer", `a\b.cer`, "..", "a..b", ".", ""}
	for _, name := range unsafeNames {
		raw := buildManifestEContent(manifestBuildOptions{
			files: []FileAndHash{{Name: name, Hash: hash}},
		})
		if _, err := ParseManifest(raw); !errors.Is(err, ErrUnsafeFileName) {
			t.Fatalf("name %q: want ErrUnsafeFileName, got %v", name, err)
		}
	}

	// Duplicate file names.
	dup := buildManifestEContent(manifestBuildOptions{
		files: []FileAndHash{
			{Name: "a.cer", Hash: hash},
			{Name: "a.cer", Hash: hash},
		},
	})
	if _, err := ParseManifest(dup); !errors.Is(err, ErrDuplicateFileName) {
		t.Fatalf("want ErrDuplicateFileName, got %v", err)
	}
}

func TestParseManifestRejectsBadHashBitString(t *testing.T) {
	// Wrong hash length (16 octets instead of 32).
	short := make([]byte, 16)
	raw := buildManifestEContent(manifestBuildOptions{
		files: []FileAndHash{{Name: "a.cer", Hash: short}},
		rawHash: map[string][]byte{
			"a.cer": derBitString(short),
		},
	})
	if _, err := ParseManifest(raw); err == nil {
		t.Fatal("short hash accepted")
	}

	// Non-zero unused bits: BIT STRING value starts at 0x01.
	raw = buildManifestEContent(manifestBuildOptions{
		files: []FileAndHash{{Name: "a.cer", Hash: sha256Of([]byte("x"))}},
		rawHash: map[string][]byte{
			"a.cer": derTLV(tagBitString, append([]byte{0x01}, make([]byte, 32)...)),
		},
	})
	if _, err := ParseManifest(raw); err == nil {
		t.Fatal("BIT STRING with unused bits accepted")
	}
}

func TestVerifyFilesDetectsMissingTamperedAndExtra(t *testing.T) {
	repo, files := sampleFiles()
	fsys := fstest.MapFS{}
	for name, data := range repo {
		fsys[name] = &fstest.MapFile{Data: append([]byte(nil), data...)}
	}

	manifest := &Manifest{FileList: files}
	if err := manifest.VerifyFiles(fsys, FileVerifyOptions{}); err != nil {
		t.Fatalf("clean repository: %v", err)
	}

	// Missing file.
	partial := fstest.MapFS{}
	for name, data := range repo {
		if name == "abc.crl" {
			continue
		}
		partial[name] = &fstest.MapFile{Data: append([]byte(nil), data...)}
	}
	err := manifest.VerifyFiles(partial, FileVerifyOptions{})
	var report *FileCheckReport
	if !errors.As(err, &report) {
		t.Fatalf("missing file: want *FileCheckReport, got %v", err)
	}
	if !containsProblem(report, ErrFileMissing, "abc.crl") {
		t.Fatalf("missing problem not reported: %v", report)
	}

	// Tampered file: hash mismatch only.
	tampered := fstest.MapFS{}
	for name, data := range repo {
		changed := append([]byte(nil), data...)
		if name == "roa.roa" {
			changed[0] ^= 0xff
		}
		tampered[name] = &fstest.MapFile{Data: changed}
	}
	err = manifest.VerifyFiles(tampered, FileVerifyOptions{})
	if !errors.As(err, &report) {
		t.Fatalf("tampered: want *FileCheckReport, got %v", err)
	}
	if !containsProblem(report, ErrFileHashMismatch, "roa.roa") {
		t.Fatalf("mismatch not reported: %v", report)
	}

	// Extra file only matters with RejectExtras.
	withExtra := fstest.MapFS{}
	for name, data := range repo {
		withExtra[name] = &fstest.MapFile{Data: append([]byte(nil), data...)}
	}
	withExtra["intruder.txt"] = &fstest.MapFile{Data: []byte("not on manifest")}
	if err := manifest.VerifyFiles(withExtra, FileVerifyOptions{}); err != nil {
		t.Fatalf("extra file tolerated by default: %v", err)
	}
	err = manifest.VerifyFiles(withExtra, FileVerifyOptions{RejectExtras: true})
	if !errors.As(err, &report) {
		t.Fatalf("extra: want *FileCheckReport, got %v", err)
	}
	if !containsProblem(report, ErrUnexpectedFile, "intruder.txt") {
		t.Fatalf("extra not reported: %v", report)
	}
}

func containsProblem(report *FileCheckReport, kind error, name string) bool {
	for _, p := range report.Problems {
		if errors.Is(p.Kind, kind) && p.Name == name {
			return true
		}
	}
	return false
}

func TestVerifyFilesRealDirFS(t *testing.T) {
	repo, files := sampleFiles()
	dir := t.TempDir()
	for name, data := range repo {
		if err := writeTestFile(dir, name, data); err != nil {
			t.Fatal(err)
		}
	}
	manifest := &Manifest{FileList: files}
	var fsys fs.FS = osDirFS(dir)
	if err := manifest.VerifyFiles(fsys, FileVerifyOptions{RejectExtras: true}); err != nil {
		t.Fatalf("os.DirFS verification: %v", err)
	}
}

func TestManifestTrailingDERGarbageRejected(t *testing.T) {
	raw := buildManifestEContent(manifestBuildOptions{})
	if _, err := ParseManifest(append(append([]byte{}, raw...), 0x00)); !errors.Is(err, ErrDER) {
		t.Fatalf("trailing byte: want ErrDER, got %v", err)
	}
}

func TestEmptyFileListAccepted(t *testing.T) {
	raw := buildManifestEContent(manifestBuildOptions{files: nil})
	m, err := ParseManifest(raw)
	if err != nil {
		t.Fatalf("empty fileList: %v", err)
	}
	if len(m.FileList) != 0 {
		t.Fatalf("fileList = %d", len(m.FileList))
	}
}
