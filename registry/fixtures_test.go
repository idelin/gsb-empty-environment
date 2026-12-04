package registry_test

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-22850fc754/registry"
)

var testContext = context.Background()

func digestFor(data []byte) registry.Digest {
	sum := sha256.Sum256(data)
	return registry.Digest(registry.SHA256Algorithm + ":" + hex.EncodeToString(sum[:]))
}

func descriptorForBytes(data []byte, mediaType string) registry.Descriptor {
	return registry.Descriptor{
		MediaType: mediaType,
		Digest:    digestFor(data),
		Size:      int64(len(data)),
	}
}

func descriptorForRaw(raw []byte, mediaType string) registry.Descriptor {
	return descriptorForBytes(raw, mediaType)
}

func mustMarshal(t *testing.T, value any) []byte {
	t.Helper()
	raw, err := json.Marshal(value)
	if err != nil {
		t.Fatalf("marshal %T: %v", value, err)
	}
	return raw
}

func putBlob(t *testing.T, r *registry.Registry, repository string, data []byte, mediaType string) registry.Digest {
	t.Helper()
	digest, err := r.PutBlob(testContext, repository, data, mediaType)
	if err != nil {
		t.Fatalf("PutBlob(%s): %v", repository, err)
	}
	if digest != digestFor(data) {
		t.Fatalf("PutBlob digest = %s, want %s", digest, digestFor(data))
	}
	return digest
}

func putRawManifest(t *testing.T, r *registry.Registry, repository string, raw []byte) registry.Digest {
	t.Helper()
	digest, err := r.PutManifest(testContext, repository, raw)
	if err != nil {
		t.Fatalf("PutManifest(%s): %v", repository, err)
	}
	if digest != digestFor(raw) {
		t.Fatalf("PutManifest digest = %s, want %s", digest, digestFor(raw))
	}
	return digest
}

func putManifestValue(t *testing.T, r *registry.Registry, repository string, value any) registry.Digest {
	t.Helper()
	return putRawManifest(t, r, repository, mustMarshal(t, value))
}

func newTestRegistry(t *testing.T, options ...registry.Option) *registry.Registry {
	t.Helper()
	allOptions := append([]registry.Option{registry.WithGraceWindow(0)}, options...)
	r := registry.NewRegistry(allOptions...)
	t.Cleanup(func() {})
	return r
}

func assertManifestExists(t *testing.T, r *registry.Registry, digest registry.Digest, want bool) {
	t.Helper()
	if got := r.HasManifest(digest); got != want {
		t.Fatalf("HasManifest(%s) = %t, want %t", digest, got, want)
	}
}

func assertBlobExists(t *testing.T, r *registry.Registry, digest registry.Digest, want bool) {
	t.Helper()
	if got := r.HasBlob(digest); got != want {
		t.Fatalf("HasBlob(%s) = %t, want %t", digest, got, want)
	}
}

func digestSet(digests ...registry.Digest) map[registry.Digest]struct{} {
	set := make(map[registry.Digest]struct{}, len(digests))
	for _, digest := range digests {
		set[digest] = struct{}{}
	}
	return set
}

func containsDigest(digests []registry.Digest, wanted registry.Digest) bool {
	for _, digest := range digests {
		if digest == wanted {
			return true
		}
	}
	return false
}

func findReferrerDescriptor(t *testing.T, index *registry.Index, digest registry.Digest) (registry.Descriptor, bool) {
	t.Helper()
	for _, descriptor := range index.Manifests {
		if descriptor.Digest == digest {
			return descriptor, true
		}
	}
	return registry.Descriptor{}, false
}

type nestedFixture struct {
	Repository   string
	ConfigAMD    registry.Digest
	LayerAMD     registry.Digest
	ConfigARM    registry.Digest
	LayerARM     registry.Digest
	AMDManifest  registry.Digest
	ARMManifest  registry.Digest
	AMDIndex     registry.Digest
	ARMIndex     registry.Digest
	TopIndex     registry.Digest
	AMDSize      int64
	ARMIndexSize int64
	TopSize      int64
}

// seedNestedImage creates top index -> platform indexes -> image manifests
// -> config/layers and tags the top index as v1.
func seedNestedImage(t *testing.T, r *registry.Registry, repository string) nestedFixture {
	t.Helper()
	fixture := nestedFixture{Repository: repository}

	fixture.ConfigAMD = putBlob(t, r, repository,
		[]byte(`{"architecture":"amd64","os":"linux","component":"amd"}`),
		registry.MediaTypeImageConfig)
	fixture.LayerAMD = putBlob(t, r, repository,
		[]byte("amd64-layer-content-0123456789"),
		registry.MediaTypeLayerTarGzip)
	fixture.ConfigARM = putBlob(t, r, repository,
		[]byte(`{"architecture":"arm64","os":"linux","component":"arm"}`),
		registry.MediaTypeImageConfig)
	fixture.LayerARM = putBlob(t, r, repository,
		[]byte("arm64-layer-content-abcdefghijklmnop"),
		registry.MediaTypeLayerTarGzip)

	amdManifest := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		Config: &registry.Descriptor{
			MediaType: registry.MediaTypeImageConfig,
			Digest:    fixture.ConfigAMD,
			Size:      int64(len(`{"architecture":"amd64","os":"linux","component":"amd"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: registry.MediaTypeLayerTarGzip,
			Digest:    fixture.LayerAMD,
			Size:      int64(len("amd64-layer-content-0123456789")),
		}},
		Annotations: map[string]string{"org.example.arch": "amd64"},
	}
	amdRaw := mustMarshal(t, amdManifest)
	fixture.AMDManifest = putRawManifest(t, r, repository, amdRaw)
	fixture.AMDSize = int64(len(amdRaw))

	armManifest := registry.Manifest{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageManifest,
		Config: &registry.Descriptor{
			MediaType: registry.MediaTypeImageConfig,
			Digest:    fixture.ConfigARM,
			Size:      int64(len(`{"architecture":"arm64","os":"linux","component":"arm"}`)),
		},
		Layers: []registry.Descriptor{{
			MediaType: registry.MediaTypeLayerTarGzip,
			Digest:    fixture.LayerARM,
			Size:      int64(len("arm64-layer-content-abcdefghijklmnop")),
		}},
		Annotations: map[string]string{"org.example.arch": "arm64"},
	}
	armRaw := mustMarshal(t, armManifest)
	fixture.ARMManifest = putRawManifest(t, r, repository, armRaw)

	amdIndex := registry.Index{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageIndex,
		Manifests: []registry.Descriptor{{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    fixture.AMDManifest,
			Size:      fixture.AMDSize,
			Platform:  &registry.Platform{Architecture: "amd64", OS: "linux"},
		}},
	}
	amdIndexRaw := mustMarshal(t, amdIndex)
	fixture.AMDIndex = putRawManifest(t, r, repository, amdIndexRaw)

	armIndex := registry.Index{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageIndex,
		Manifests: []registry.Descriptor{{
			MediaType: registry.MediaTypeImageManifest,
			Digest:    fixture.ARMManifest,
			Size:      int64(len(armRaw)),
			Platform:  &registry.Platform{Architecture: "arm64", OS: "linux"},
		}},
	}
	armIndexRaw := mustMarshal(t, armIndex)
	fixture.ARMIndex = putRawManifest(t, r, repository, armIndexRaw)
	fixture.ARMIndexSize = int64(len(armIndexRaw))

	topIndex := registry.Index{
		SchemaVersion: 2,
		MediaType:     registry.MediaTypeImageIndex,
		Manifests: []registry.Descriptor{
			{
				MediaType: registry.MediaTypeImageIndex,
				Digest:    fixture.AMDIndex,
				Size:      int64(len(amdIndexRaw)),
				Platform:  &registry.Platform{Architecture: "amd64", OS: "linux"},
			},
			{
				MediaType: registry.MediaTypeImageIndex,
				Digest:    fixture.ARMIndex,
				Size:      int64(len(armIndexRaw)),
				Platform:  &registry.Platform{Architecture: "arm64", OS: "linux"},
			},
		},
	}
	topRaw := mustMarshal(t, topIndex)
	fixture.TopIndex = putRawManifest(t, r, repository, topRaw)
	fixture.TopSize = int64(len(topRaw))

	if previous, err := r.Tag(testContext, repository, "v1", fixture.TopIndex); err != nil {
		t.Fatalf("Tag v1: %v", err)
	} else if previous != "" {
		t.Fatalf("Tag v1 replaced unexpected digest %s", previous)
	}
	return fixture
}

type mutableClock struct {
	mu  sync.Mutex
	now time.Time
}

func newMutableClock(now time.Time) *mutableClock {
	return &mutableClock{now: now}
}

func (c *mutableClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *mutableClock) Advance(duration time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(duration)
}
