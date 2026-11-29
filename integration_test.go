package rpki

import (
	"errors"
	"math/big"
	"testing"
	"time"
)

// TestEndToEndSignedManifestFlow exercises the full path a repository
// synchronization service would take: build a signed CMS object carrying a
// manifest, verify it, check the hosted files and drive the state machine
// through two consecutive publication cycles.
func TestEndToEndSignedManifestFlow(t *testing.T) {
	f := newFixture()
	clock := &fixedClock{t: time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)}
	validator := NewValidator(NewMemoryStore(), WithClock(func() time.Time { return clock.t }))

	repo, list := sampleFiles()

	build := func(number int64, this time.Time) []byte {
		manifestDER := buildManifestEContent(manifestBuildOptions{
			number:     big.NewInt(number),
			thisUpdate: this,
			nextUpdate: this.Add(12 * time.Hour),
			files:      list,
		})
		return f.buildCMS(cmsBuildOptions{eContent: manifestDER})
	}

	first := build(100, clock.t.Add(-30*time.Minute))
	obj, manifest, err := validator.ValidateAndAccept(first, VerifyOptions{Parent: f.caCert, Now: time.Now().UTC()})
	if err != nil {
		t.Fatalf("first ValidateAndAccept: %v", err)
	}
	if !errors.Is(manifest.VerifyFiles(mapRepoFS(repo), FileVerifyOptions{RejectExtras: true}), nil) {
		t.Fatalf("file verification: %v", err)
	}
	if len(obj.AKI) == 0 {
		t.Fatal("AKI missing on signed object")
	}

	// Second publication cycle: higher number and later thisUpdate succeeds.
	second := build(101, clock.t.Add(-15*time.Minute))
	if _, _, err := validator.ValidateAndAccept(second, VerifyOptions{Parent: f.caCert, Now: time.Now().UTC()}); err != nil {
		t.Fatalf("second ValidateAndAccept: %v", err)
	}

	// Replaying an already-seen sequence number (number 101) is blocked
	// as a replay; number 100 below the committed value is a rollback.
	if _, _, err := validator.ValidateAndAccept(second, VerifyOptions{Parent: f.caCert, Now: time.Now().UTC()}); !errors.Is(err, ErrManifestNumberReplay) {
		t.Fatalf("replay: want ErrManifestNumberReplay, got %v", err)
	}
	if _, _, err := validator.ValidateAndAccept(first, VerifyOptions{Parent: f.caCert, Now: time.Now().UTC()}); !errors.Is(err, ErrManifestNumberRollback) {
		t.Fatalf("rollback: want ErrManifestNumberRollback, got %v", err)
	}

	// Freeze the clock past nextUpdate to prove expiry is enforced end-to-end.
	clock.t = clock.t.Add(13 * time.Hour)
	thirdThis := clock.t.Add(-30 * time.Minute)
	thirdManifest := buildManifestEContent(manifestBuildOptions{
		number:     big.NewInt(102),
		thisUpdate: thirdThis,
		nextUpdate: thirdThis.Add(15 * time.Minute),
		files:      list,
	})
	third := f.buildCMS(cmsBuildOptions{eContent: thirdManifest})
	if _, _, err := validator.ValidateAndAccept(third, VerifyOptions{Parent: f.caCert, Now: time.Now().UTC()}); !errors.Is(err, ErrManifestExpired) {
		t.Fatalf("expired end-to-end: want ErrManifestExpired, got %v", err)
	}
}

func TestEndToEndTamperedFileRejected(t *testing.T) {
	f := newFixture()
	repo, list := sampleFiles()
	manifestDER := buildManifestEContent(manifestBuildOptions{
		number:     big.NewInt(7),
		thisUpdate: time.Now().UTC().Add(-time.Hour),
		nextUpdate: time.Now().UTC().Add(time.Hour),
		files:      list,
	})
	raw := f.buildCMS(cmsBuildOptions{eContent: manifestDER})
	obj, err := ParseSignedObject(raw)
	if err != nil {
		t.Fatal(err)
	}
	if err := obj.Verify(VerifyOptions{Parent: f.caCert}); err != nil {
		t.Fatalf("Verify: %v", err)
	}
	manifest, err := ParseManifest(obj.EContent)
	if err != nil {
		t.Fatal(err)
	}

	tampered := make(map[string][]byte, len(repo))
	for name, data := range repo {
		tampered[name] = append([]byte(nil), data...)
	}
	tampered["abc.crl"] = append(tampered["abc.crl"], 'X')

	var report *FileCheckReport
	if err := manifest.VerifyFiles(mapRepoFS(tampered), FileVerifyOptions{}); !errors.As(err, &report) {
		t.Fatalf("tampered repo: want *FileCheckReport, got %v", err)
	}
	if !containsProblem(report, ErrFileHashMismatch, "abc.crl") {
		t.Fatalf("expected mismatch report: %v", report)
	}
}
