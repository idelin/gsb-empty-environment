package registry_test

import (
	"errors"
	"reflect"
	"testing"

	"prescreen.local/ps-22850fc754/registry"
)

func TestCrossRepositoryBlobMountAndReferenceConservation(t *testing.T) {
	r := newTestRegistry(t)
	sourceRepository := "mount/source"
	targetRepository := "mount/target"
	payload := make([]byte, 4096)
	for i := range payload {
		payload[i] = byte(i % 251)
	}
	blobDigest := putBlob(t, r, sourceRepository, payload, registry.MediaTypeLayerTarGzip)

	if count := r.BlobReferenceCount(blobDigest); count != 1 {
		t.Fatalf("initial reference count = %d, want 1", count)
	}
	if repositories := r.BlobRepositories(blobDigest); len(repositories) != 1 || repositories[0] != sourceRepository {
		t.Fatalf("initial owners = %v", repositories)
	}

	authorizer := func(request registry.MountRequest) error {
		if request.SourceRepository != sourceRepository ||
			request.TargetRepository != targetRepository ||
			request.Digest != blobDigest {
			return errors.New("unexpected mount request")
		}
		return nil
	}
	if err := r.MountBlob(testContext, targetRepository, sourceRepository, blobDigest, authorizer); err != nil {
		t.Fatalf("authorized mount failed: %v", err)
	}
	if count := r.BlobReferenceCount(blobDigest); count != 2 {
		t.Fatalf("mounted reference count = %d, want 2", count)
	}
	if repositories := r.BlobRepositories(blobDigest); len(repositories) != 2 {
		t.Fatalf("owners after mount = %v", repositories)
	}
	if !r.RepositoryHasBlob(sourceRepository, blobDigest) || !r.RepositoryHasBlob(targetRepository, blobDigest) {
		t.Fatal("both repositories must reference mounted blob")
	}

	first, ok := r.BlobData(blobDigest)
	if !ok {
		t.Fatal("mounted blob data unavailable")
	}
	second, ok := r.BlobData(blobDigest)
	if !ok || reflect.ValueOf(first).Pointer() != reflect.ValueOf(second).Pointer() {
		t.Fatal("BlobData did not return the shared content-addressed backing array")
	}

	deniedRepository := "mount/denied"
	deniedErr := r.MountBlob(testContext, deniedRepository, sourceRepository, blobDigest,
		func(registry.MountRequest) error { return registry.ErrMountDenied })
	if !errors.Is(deniedErr, registry.ErrMountDenied) {
		t.Fatalf("denied mount error = %v, want ErrMountDenied", deniedErr)
	}
	if r.RepositoryExists(deniedRepository) {
		t.Fatal("denied mount created target repository")
	}
	if count := r.BlobReferenceCount(blobDigest); count != 2 {
		t.Fatalf("denied mount changed reference count to %d", count)
	}

	if err := r.MountBlob(testContext, targetRepository, sourceRepository, blobDigest, nil); err != nil {
		t.Fatalf("idempotent mount failed: %v", err)
	}
	if count := r.BlobReferenceCount(blobDigest); count != 2 {
		t.Fatalf("idempotent mount reference count = %d, want 2", count)
	}

	defaultDenied := registry.NewRegistry(registry.WithGraceWindow(0), registry.WithMountAuthorizer(
		func(registry.MountRequest) error { return registry.ErrMountDenied },
	))
	deniedDigest := putBlob(t, defaultDenied, sourceRepository, []byte("policy"), registry.MediaTypeOctetStream)
	if err := defaultDenied.MountBlob(testContext, targetRepository, sourceRepository, deniedDigest, nil); !errors.Is(err, registry.ErrMountDenied) {
		t.Fatalf("default authorizer error = %v, want ErrMountDenied", err)
	}

	if err := r.MountBlob(testContext, targetRepository, "mount/missing-source", blobDigest, nil); !errors.Is(err, registry.ErrRepositoryNotFound) {
		t.Fatalf("missing source error = %v, want ErrRepositoryNotFound", err)
	}

	manifest := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		Layers: []registry.Descriptor{{
			MediaType: registry.MediaTypeLayerTarGzip,
			Digest:    blobDigest,
			Size:      int64(len(payload)),
		}},
	}
	manifestDigest := putManifestValue(t, r, sourceRepository, manifest)
	if _, err := r.Tag(testContext, sourceRepository, "pinned", manifestDigest); err != nil {
		t.Fatalf("Tag pinned: %v", err)
	}

	report, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC with shared mounted blob: %v", err)
	}
	if len(report.Deleted) != 0 {
		t.Fatalf("shared reachable blob was swept: %+v", report.Deleted)
	}
	assertBlobExists(t, r, blobDigest, true)
	if count := r.BlobReferenceCount(blobDigest); count != 2 {
		t.Fatalf("GC changed shared reference count to %d, want 2", count)
	}
	if !r.RepositoryHasBlob(sourceRepository, blobDigest) || !r.RepositoryHasBlob(targetRepository, blobDigest) {
		t.Fatal("GC removed one side of a shared repository reference")
	}

	if _, removed, err := r.DeleteTag(testContext, sourceRepository, "pinned"); err != nil || !removed {
		t.Fatalf("DeleteTag pinned removed=%v err=%v", removed, err)
	}
	report, err = r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC after source tag removal: %v", err)
	}
	assertManifestExists(t, r, manifestDigest, false)
	assertBlobExists(t, r, blobDigest, false)
	if count := r.BlobReferenceCount(blobDigest); count != 0 {
		t.Fatalf("unreachable shared blob reference count = %d, want 0", count)
	}
	if r.RepositoryHasBlob(sourceRepository, blobDigest) || r.RepositoryHasBlob(targetRepository, blobDigest) {
		t.Fatal("GC did not remove all shared repository references")
	}
}
