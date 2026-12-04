package registry_test

import (
	"errors"
	"strings"
	"testing"

	"prescreen.local/ps-22850fc754/registry"
)

func TestDeleteManifestIndexGuardAndCascade(t *testing.T) {
	r := newTestRegistry(t)
	repository := "delete/app"
	fixture := seedNestedImage(t, r, repository)

	_, err := r.DeleteManifest(testContext, repository, fixture.AMDManifest)
	var referenceError *registry.ManifestReferenceError
	if !errors.As(err, &referenceError) {
		t.Fatalf("DeleteManifest(leaf) error = %v, want ManifestReferenceError", err)
	}
	if !errors.Is(err, registry.ErrManifestReferenced) {
		t.Fatalf("error %v does not wrap ErrManifestReferenced", err)
	}
	if len(referenceError.Parents) != 1 || referenceError.Parents[0] != fixture.AMDIndex {
		t.Fatalf("parents = %v, want [%s]", referenceError.Parents, fixture.AMDIndex)
	}
	assertManifestExists(t, r, fixture.AMDManifest, true)

	_, err = r.DeleteManifest(testContext, repository, fixture.AMDIndex)
	if !errors.As(err, &referenceError) {
		t.Fatalf("DeleteManifest(child index) error = %v, want ManifestReferenceError", err)
	}
	if len(referenceError.Parents) != 1 || referenceError.Parents[0] != fixture.TopIndex {
		t.Fatalf("index parents = %v, want [%s]", referenceError.Parents, fixture.TopIndex)
	}
	assertManifestExists(t, r, fixture.AMDIndex, true)

	result, err := r.DeleteManifest(testContext, repository, fixture.AMDManifest, registry.WithCascadeDelete())
	if err != nil {
		t.Fatalf("cascade DeleteManifest: %v", err)
	}
	deletedSet := digestSet(result.Deleted...)
	for _, expected := range []registry.Digest{fixture.AMDManifest, fixture.AMDIndex, fixture.TopIndex} {
		if _, ok := deletedSet[expected]; !ok {
			t.Fatalf("cascade result %v does not include %s", result.Deleted, expected)
		}
		assertManifestExists(t, r, expected, false)
	}
	if len(result.RemovedTags) != 1 {
		t.Fatalf("RemovedTags = %+v, want one v1 binding", result.RemovedTags)
	}
	if result.RemovedTags[0].Repository != repository ||
		result.RemovedTags[0].Tag != "v1" ||
		result.RemovedTags[0].Digest != fixture.TopIndex {
		t.Fatalf("unexpected removed tag: %+v", result.RemovedTags[0])
	}
	if tagged, ok := r.ResolveTag(repository, "v1"); ok || tagged != "" {
		t.Fatalf("v1 tag still resolves to %s (%v)", tagged, ok)
	}

	for _, digest := range []registry.Digest{
		fixture.ConfigAMD, fixture.LayerAMD, fixture.ConfigARM, fixture.LayerARM,
	} {
		assertBlobExists(t, r, digest, true)
	}

	report, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("GC after cascade: %v", err)
	}
	if len(report.DeletedBlobs) != 4 {
		t.Fatalf("after cascade GC deleted blobs %v, want four", report.DeletedBlobs)
	}
	for _, digest := range []registry.Digest{
		fixture.ConfigAMD, fixture.LayerAMD, fixture.ConfigARM, fixture.LayerARM,
	} {
		assertBlobExists(t, r, digest, false)
	}
}

func TestDeleteTagOnlyUnbindsAndGCRecsClaims(t *testing.T) {
	r := newTestRegistry(t)
	repository := "tag/app"
	configDigest := putBlob(t, r, repository, []byte(`{"architecture":"amd64"}`), registry.MediaTypeImageConfig)
	layerDigest := putBlob(t, r, repository, []byte("tag-only-layer"), registry.MediaTypeLayerTarGzip)
	manifest := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		Config: &registry.Descriptor{
			MediaType: registry.MediaTypeImageConfig,
			Digest:    configDigest,
			Size:      int64(len(`{"architecture":"amd64"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: registry.MediaTypeLayerTarGzip,
			Digest:    layerDigest,
			Size:      int64(len("tag-only-layer")),
		}},
	}
	manifestDigest := putManifestValue(t, r, repository, manifest)
	if previous, err := r.Tag(testContext, repository, "latest", manifestDigest); err != nil || previous != "" {
		t.Fatalf("Tag latest previous=%q err=%v", previous, err)
	}

	deletedDigest, removed, err := r.DeleteTag(testContext, repository, "latest")
	if err != nil || !removed || deletedDigest != manifestDigest {
		t.Fatalf("DeleteTag = %s,%v,%v", deletedDigest, removed, err)
	}
	if _, ok := r.ResolveTag(repository, "latest"); ok {
		t.Fatal("tag still resolves after DeleteTag")
	}
	assertManifestExists(t, r, manifestDigest, true)
	assertBlobExists(t, r, configDigest, true)
	assertBlobExists(t, r, layerDigest, true)
	if count := r.BlobReferenceCount(layerDigest); count != 1 {
		t.Fatalf("layer reference count after untag = %d, want 1", count)
	}

	report, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("RunGC after untag: %v", err)
	}
	if !containsDigest(report.DeletedManifests, manifestDigest) {
		t.Fatalf("manifest not swept after tag removal: %v", report.DeletedManifests)
	}
	assertManifestExists(t, r, manifestDigest, false)
	assertBlobExists(t, r, configDigest, false)
	assertBlobExists(t, r, layerDigest, false)
	if count := r.BlobReferenceCount(layerDigest); count != 0 {
		t.Fatalf("layer reference count after GC = %d, want 0", count)
	}
}

func TestDeleteManifestMissingRepositoryAndDigest(t *testing.T) {
	r := newTestRegistry(t)
	missingDigest := registry.Digest("sha256:" + strings.Repeat("a", 64))
	_, err := r.DeleteManifest(testContext, "missing/repo", missingDigest)
	if !errors.Is(err, registry.ErrRepositoryNotFound) {
		t.Fatalf("missing repository error = %v", err)
	}
}
