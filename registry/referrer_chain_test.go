package registry_test

import (
	"testing"

	"prescreen.local/ps-22850fc754/registry"
)

func TestChainedSubjectReferrersFormReachableClosure(t *testing.T) {
	r := newTestRegistry(t)
	repository := "chain/app"

	rootConfig := putBlob(t, r, repository, []byte(`{"chain":"root"}`), registry.MediaTypeImageConfig)
	rootLayer := putBlob(t, r, repository, []byte("root-layer"), registry.MediaTypeLayerTarGzip)
	rootManifest := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		Config: &registry.Descriptor{
			MediaType: registry.MediaTypeImageConfig,
			Digest:    rootConfig,
			Size:      int64(len(`{"chain":"root"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: registry.MediaTypeLayerTarGzip,
			Digest:    rootLayer,
			Size:      int64(len("root-layer")),
		}},
	}
	rootDigest := putManifestValue(t, r, repository, rootManifest)
	if _, err := r.Tag(testContext, repository, "v1", rootDigest); err != nil {
		t.Fatalf("Tag root: %v", err)
	}
	rootInfo, _ := r.ManifestInfo(rootDigest)

	signatureLayer := putBlob(t, r, repository, []byte("signature-chain-layer"), "application/vnd.example.signature.layer")
	signature := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		ArtifactType:  "application/vnd.example.signature",
		Layers: []registry.Descriptor{{
			MediaType: "application/vnd.example.signature.layer",
			Digest:    signatureLayer,
			Size:      int64(len("signature-chain-layer")),
		}},
		Subject: &registry.Descriptor{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    rootDigest,
			Size:      rootInfo.Size,
		},
	}
	signatureDigest := putManifestValue(t, r, repository, signature)
	signatureInfo, _ := r.ManifestInfo(signatureDigest)

	attestationLayer := putBlob(t, r, repository, []byte("attestation-chain-layer"), "application/vnd.example.attestation.layer")
	attestation := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		ArtifactType:  "application/vnd.example.attestation",
		Layers: []registry.Descriptor{{
			MediaType: "application/vnd.example.attestation.layer",
			Digest:    attestationLayer,
			Size:      int64(len("attestation-chain-layer")),
		}},
		Subject: &registry.Descriptor{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    signatureDigest,
			Size:      signatureInfo.Size,
		},
	}
	attestationDigest := putManifestValue(t, r, repository, attestation)

	rootReferrers, err := r.Referrers(testContext, repository, rootDigest)
	if err != nil {
		t.Fatalf("root Referrers: %v", err)
	}
	if len(rootReferrers.Manifests) != 1 || rootReferrers.Manifests[0].Digest != signatureDigest {
		t.Fatalf("root direct referrers = %+v", rootReferrers.Manifests)
	}
	signatureReferrers, err := r.Referrers(testContext, repository, signatureDigest)
	if err != nil {
		t.Fatalf("signature Referrers: %v", err)
	}
	if len(signatureReferrers.Manifests) != 1 || signatureReferrers.Manifests[0].Digest != attestationDigest {
		t.Fatalf("signature direct referrers = %+v", signatureReferrers.Manifests)
	}

	report, err := r.RunGC(testContext)
	if err != nil {
		t.Fatalf("RunGC chain: %v", err)
	}
	if len(report.Deleted) != 0 {
		t.Fatalf("chained reachable graph was deleted: %v", report.Deleted)
	}
	for _, digest := range []registry.Digest{rootDigest, signatureDigest, attestationDigest} {
		assertManifestExists(t, r, digest, true)
		if report.Mark.Colors[digest] != registry.ColorBlack {
			t.Fatalf("%s color = %v, want black", digest, report.Mark.Colors[digest])
		}
	}
	for _, digest := range []registry.Digest{rootConfig, rootLayer, signatureLayer, attestationLayer} {
		assertBlobExists(t, r, digest, true)
	}
}
