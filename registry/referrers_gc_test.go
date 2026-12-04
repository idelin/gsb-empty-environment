package registry_test

import (
	"encoding/json"
	"errors"
	"strings"
	"testing"

	"prescreen.local/ps-22850fc754/registry"
)

func TestDigestAndFallbackTag(t *testing.T) {
	digest := registry.Digest("sha256:" + strings.Repeat("a", 64))
	if err := digest.Validate(); err != nil {
		t.Fatalf("valid digest rejected: %v", err)
	}
	if got := digest.FallbackTag(); got != "sha256-"+strings.Repeat("a", 64) {
		t.Fatalf("FallbackTag() = %q", got)
	}
	if _, err := registry.ParseDigest("sha256:" + strings.Repeat("z", 64)); err == nil {
		t.Fatal("non-hex digest was accepted")
	}
	if err := registry.Digest("md5:" + strings.Repeat("a", 32)).Validate(); !errors.Is(err, registry.ErrInvalidDigest) {
		t.Fatalf("unsupported algorithm error = %v", err)
	}
	if err := registry.VerifyDigest(registry.NewSHA256Digest([]byte("abc")), []byte("abc")); err != nil {
		t.Fatalf("VerifyDigest failed: %v", err)
	}
}

func TestNestedIndexReferrersAndGarbageCollection(t *testing.T) {
	r := newTestRegistry(t)
	repository := "example/app"
	fixture := seedNestedImage(t, r, repository)

	signatureType := "application/vnd.example.signature"
	sbomType := "application/vnd.example.sbom.v1"
	plainConfigType := "application/vnd.example.plain-config"

	signatureConfig := putBlob(t, r, repository, []byte(`{"signature":"config"}`), "application/vnd.example.signature.config")
	signatureLayer := putBlob(t, r, repository, []byte("signature-layer-bytes"), "application/vnd.example.signature.layer")
	signatureManifest := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		ArtifactType:  signatureType,
		Config: &registry.Descriptor{
			MediaType: "application/vnd.example.signature.config",
			Digest:    signatureConfig,
			Size:      int64(len(`{"signature":"config"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: "application/vnd.example.signature.layer",
			Digest:    signatureLayer,
			Size:      int64(len("signature-layer-bytes")),
		}},
		Subject: &registry.Descriptor{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    fixture.AMDManifest,
			Size:      fixture.AMDSize,
		},
		Annotations: map[string]string{"io.example.signature": "test-signature"},
	}
	signatureDigest := putManifestValue(t, r, repository, signatureManifest)

	sbomConfig := putBlob(t, r, repository, []byte(`{"sbom":"spdx"}`), "application/vnd.example.sbom.config")
	sbomLayer := putBlob(t, r, repository, []byte("sbom-layer-bytes"), "application/vnd.example.sbom.layer")
	sbomManifest := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		ArtifactType:  sbomType,
		Config: &registry.Descriptor{
			MediaType: "application/vnd.example.sbom.config",
			Digest:    sbomConfig,
			Size:      int64(len(`{"sbom":"spdx"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: "application/vnd.example.sbom.layer",
			Digest:    sbomLayer,
			Size:      int64(len("sbom-layer-bytes")),
		}},
		Subject: &registry.Descriptor{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    fixture.AMDManifest,
			Size:      fixture.AMDSize,
		},
	}
	sbomDigest := putManifestValue(t, r, repository, sbomManifest)

	plainConfig := putBlob(t, r, repository, []byte(`{"artifact":"plain"}`), plainConfigType)
	plainLayer := putBlob(t, r, repository, []byte("plain-referrer-layer"), "application/vnd.example.plain.layer")
	plainReferrer := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		Config: &registry.Descriptor{
			MediaType: plainConfigType,
			Digest:    plainConfig,
			Size:      int64(len(`{"artifact":"plain"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: "application/vnd.example.plain.layer",
			Digest:    plainLayer,
			Size:      int64(len("plain-referrer-layer")),
		}},
		Subject: &registry.Descriptor{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    fixture.AMDManifest,
			Size:      fixture.AMDSize,
		},
	}
	plainDigest := putManifestValue(t, r, repository, plainReferrer)

	orphanSubjectConfig := putBlob(t, r, repository, []byte(`{"orphan":"subject"}`), registry.MediaTypeImageConfig)
	orphanSubjectLayer := putBlob(t, r, repository, []byte("orphan-subject-layer"), registry.MediaTypeLayerTar)
	orphanSubject := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		Config: &registry.Descriptor{
			MediaType: registry.MediaTypeImageConfig,
			Digest:    orphanSubjectConfig,
			Size:      int64(len(`{"orphan":"subject"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: registry.MediaTypeLayerTar,
			Digest:    orphanSubjectLayer,
			Size:      int64(len("orphan-subject-layer")),
		}},
	}
	orphanSubjectDigest := putManifestValue(t, r, repository, orphanSubject)
	orphanSubjectInfo, ok := r.ManifestInfo(orphanSubjectDigest)
	if !ok {
		t.Fatal("orphan subject manifest missing after put")
	}

	orphanReferrerLayer := putBlob(t, r, repository, []byte("orphan-referrer-layer"), "application/vnd.example.orphan.layer")
	orphanReferrer := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		ArtifactType:  "application/vnd.example.orphan-attestation",
		Layers: []registry.Descriptor{{
			MediaType: "application/vnd.example.orphan.layer",
			Digest:    orphanReferrerLayer,
			Size:      int64(len("orphan-referrer-layer")),
		}},
		Subject: &registry.Descriptor{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    orphanSubjectDigest,
			Size:      orphanSubjectInfo.Size,
		},
	}
	orphanReferrerDigest := putManifestValue(t, r, repository, orphanReferrer)
	danglingBlob := putBlob(t, r, repository, []byte("unreferenced-blob"), registry.MediaTypeOctetStream)

	allReferrers, err := r.Referrers(testContext, repository, fixture.AMDManifest)
	if err != nil {
		t.Fatalf("Referrers: %v", err)
	}
	if allReferrers.SchemaVersion != 2 || allReferrers.MediaType != registry.MediaTypeImageIndex {
		t.Fatalf("unexpected referrer index: %+v", allReferrers)
	}
	if len(allReferrers.Manifests) != 3 {
		t.Fatalf("len(Referrers) = %d, want 3: %+v", len(allReferrers.Manifests), allReferrers.Manifests)
	}
	if descriptor, ok := findReferrerDescriptor(t, allReferrers, signatureDigest); !ok {
		t.Fatal("signature referrer missing from unfiltered list")
	} else if descriptor.ArtifactType != signatureType {
		t.Fatalf("signature artifactType = %q, want %q", descriptor.ArtifactType, signatureType)
	}

	signatureOnly, err := r.Referrers(testContext, repository, fixture.AMDManifest, registry.WithArtifactType(signatureType))
	if err != nil {
		t.Fatalf("filtered Referrers: %v", err)
	}
	if len(signatureOnly.Manifests) != 1 || signatureOnly.Manifests[0].Digest != signatureDigest {
		t.Fatalf("signature filter returned %+v", signatureOnly.Manifests)
	}

	sbomOnly, err := r.Referrers(testContext, repository, fixture.AMDManifest, registry.WithArtifactType(sbomType))
	if err != nil {
		t.Fatalf("SBOM filter: %v", err)
	}
	if len(sbomOnly.Manifests) != 1 || sbomOnly.Manifests[0].Digest != sbomDigest {
		t.Fatalf("SBOM filter returned %+v", sbomOnly.Manifests)
	}

	plainFiltered, err := r.Referrers(testContext, repository, fixture.AMDManifest, registry.WithArtifactType(plainConfigType))
	if err != nil {
		t.Fatalf("plain artifact filter: %v", err)
	}
	if len(plainFiltered.Manifests) != 1 || plainFiltered.Manifests[0].Digest != plainDigest {
		t.Fatalf("missing config-media fallback artifact type: %+v", plainFiltered.Manifests)
	}
	if plainFiltered.Manifests[0].ArtifactType != plainConfigType {
		t.Fatalf("fallback artifactType = %q, want config media type", plainFiltered.Manifests[0].ArtifactType)
	}

	missingType, err := r.Referrers(testContext, repository, fixture.AMDManifest, registry.WithArtifactType("application/vnd.example.absent"))
	if err != nil {
		t.Fatalf("empty filter query: %v", err)
	}
	if missingType == nil || missingType.Manifests == nil || len(missingType.Manifests) != 0 {
		t.Fatalf("expected non-nil empty index, got %+v", missingType)
	}
	referrerJSON, err := registry.ReferrersJSON(allReferrers)
	if err != nil {
		t.Fatalf("ReferrersJSON: %v", err)
	}
	var decodedResponse map[string]any
	if err := json.Unmarshal(referrerJSON, &decodedResponse); err != nil {
		t.Fatalf("referrer response is not JSON: %v", err)
	}
	if decodedResponse["mediaType"] != registry.MediaTypeImageIndex {
		t.Fatalf("referrer JSON mediaType = %v", decodedResponse["mediaType"])
	}

	report, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("RunGC: %v", err)
	}
	if report.Mark.Colors[fixture.TopIndex] != registry.ColorBlack {
		t.Fatalf("top index color = %v, want black", report.Mark.Colors[fixture.TopIndex])
	}
	if report.Mark.Colors[orphanSubjectDigest] != registry.ColorWhite {
		t.Fatalf("orphan subject color = %v, want white", report.Mark.Colors[orphanSubjectDigest])
	}

	liveManifests := []registry.Digest{
		fixture.TopIndex, fixture.AMDIndex, fixture.ARMIndex,
		fixture.AMDManifest, fixture.ARMManifest,
		signatureDigest, sbomDigest, plainDigest,
	}
	for _, digest := range liveManifests {
		assertManifestExists(t, r, digest, true)
	}
	liveBlobs := []registry.Digest{
		fixture.ConfigAMD, fixture.LayerAMD, fixture.ConfigARM, fixture.LayerARM,
		signatureConfig, signatureLayer,
		sbomConfig, sbomLayer,
		plainConfig, plainLayer,
	}
	for _, digest := range liveBlobs {
		assertBlobExists(t, r, digest, true)
	}

	goneManifests := []registry.Digest{orphanSubjectDigest, orphanReferrerDigest}
	goneBlobs := []registry.Digest{
		orphanSubjectConfig, orphanSubjectLayer,
		orphanReferrerLayer, danglingBlob,
	}
	for _, digest := range goneManifests {
		assertManifestExists(t, r, digest, false)
		if !containsDigest(report.DeletedManifests, digest) {
			t.Fatalf("deleted manifests %v does not contain %s", report.DeletedManifests, digest)
		}
	}
	for _, digest := range goneBlobs {
		assertBlobExists(t, r, digest, false)
		if !containsDigest(report.DeletedBlobs, digest) {
			t.Fatalf("deleted blobs %v does not contain %s", report.DeletedBlobs, digest)
		}
	}
	if len(report.Deleted) != 6 || len(report.DeletedManifests) != 2 || len(report.DeletedBlobs) != 4 {
		t.Fatalf("GC deletion counts = total %d manifests %d blobs %d; report=%+v",
			len(report.Deleted), len(report.DeletedManifests), len(report.DeletedBlobs), report)
	}

	afterGCReferrers, err := r.Referrers(testContext, repository, fixture.AMDManifest)
	if err != nil {
		t.Fatalf("Referrers after GC: %v", err)
	}
	if len(afterGCReferrers.Manifests) != 3 {
		t.Fatalf("attached referrers were not retained: %+v", afterGCReferrers.Manifests)
	}

	fallbackIndexDigest, err := r.SyncFallbackTag(testContext, repository, fixture.AMDManifest)
	if err != nil {
		t.Fatalf("SyncFallbackTag: %v", err)
	}
	fallbackTag := registry.FallbackTag(fixture.AMDManifest)
	if !strings.HasPrefix(fallbackTag, "sha256-") || strings.Contains(fallbackTag, ":") {
		t.Fatalf("invalid fallback tag %q", fallbackTag)
	}
	if tagged, ok := r.ResolveTag(repository, fallbackTag); !ok || tagged != fallbackIndexDigest {
		t.Fatalf("fallback tag %s resolved to %s (%v), want %s", fallbackTag, tagged, ok, fallbackIndexDigest)
	}
	fallbackRaw, ok := r.GetManifestJSON(fallbackIndexDigest)
	if !ok {
		t.Fatal("fallback index manifest missing")
	}
	var fallbackIndex registry.Index
	if err := json.Unmarshal(fallbackRaw, &fallbackIndex); err != nil {
		t.Fatalf("decode fallback index: %v", err)
	}
	if len(fallbackIndex.Manifests) != 3 {
		t.Fatalf("fallback index has %d descriptors, want 3", len(fallbackIndex.Manifests))
	}
	fallbackQuery, err := r.FallbackReferrers(testContext, repository, fixture.AMDManifest)
	if err != nil {
		t.Fatalf("FallbackReferrers: %v", err)
	}
	if len(fallbackQuery.Manifests) != 3 {
		t.Fatalf("fallback query returned %d descriptors", len(fallbackQuery.Manifests))
	}
	fallbackFiltered, err := r.FallbackReferrers(testContext, repository, fixture.AMDManifest, registry.WithArtifactType(signatureType))
	if err != nil {
		t.Fatalf("filtered fallback query: %v", err)
	}
	if len(fallbackFiltered.Manifests) != 1 || fallbackFiltered.Manifests[0].Digest != signatureDigest {
		t.Fatalf("filtered fallback result = %+v", fallbackFiltered.Manifests)
	}
}
