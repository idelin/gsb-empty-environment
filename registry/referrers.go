package registry

import (
	"context"
	"encoding/json"
	"fmt"
	"sort"
)

type referrerConfig struct {
	artifactTypes map[string]struct{}
}

// ReferrerOption configures Referrers queries.
type ReferrerOption func(*referrerConfig)

// WithArtifactType filters the generated Referrers index by the OCI
// artifactType query value.
func WithArtifactType(artifactType string) ReferrerOption {
	return func(config *referrerConfig) {
		if artifactType == "" {
			return
		}
		if config.artifactTypes == nil {
			config.artifactTypes = make(map[string]struct{})
		}
		config.artifactTypes[artifactType] = struct{}{}
	}
}

// WithArtifactTypes filters by any of the supplied artifact types.
func WithArtifactTypes(artifactTypes ...string) ReferrerOption {
	return func(config *referrerConfig) {
		for _, artifactType := range artifactTypes {
			if artifactType == "" {
				continue
			}
			if config.artifactTypes == nil {
				config.artifactTypes = make(map[string]struct{})
			}
			config.artifactTypes[artifactType] = struct{}{}
		}
	}
}

// Referrers builds the OCI Distribution v1.1 Referrers API response for a
// subject digest in a repository. The returned body is always a non-nil
// image index, including when no referrers exist.
func (r *Registry) Referrers(ctx context.Context, repository string, subject Digest, options ...ReferrerOption) (*Index, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if err := ValidateRepositoryName(repository); err != nil {
		return nil, err
	}
	if err := subject.Validate(); err != nil {
		return nil, err
	}

	config := referrerConfig{}
	for _, option := range options {
		option(&config)
	}

	r.mu.RLock()
	defer r.mu.RUnlock()
	repo, exists := r.repos[repository]
	if !exists {
		return nil, ErrRepositoryNotFound
	}

	referrerDigests := make([]Digest, 0, len(r.subjectRefs[subject]))
	for digest := range r.subjectRefs[subject] {
		if _, inRepository := repo.Manifests[digest]; !inRepository {
			continue
		}
		if object, exists := r.objects[digest]; exists && object.Kind == ObjectManifest {
			referrerDigests = append(referrerDigests, digest)
		}
	}
	sort.Slice(referrerDigests, func(i, j int) bool { return referrerDigests[i] < referrerDigests[j] })

	descriptors := make([]Descriptor, 0, len(referrerDigests))
	for _, digest := range referrerDigests {
		object := r.objects[digest]
		document, err := parseDocument(object.Data)
		if err != nil {
			continue
		}
		descriptor := Descriptor{
			MediaType: object.MediaType,
			Digest:    digest,
			Size:      object.Size,
		}

		switch document.kind {
		case documentManifest:
			manifest := document.manifest
			descriptor.Annotations = cloneStringMap(manifest.Annotations)
			descriptor.ArtifactType = manifest.ArtifactType
			if descriptor.ArtifactType == "" && manifest.Config != nil {
				descriptor.ArtifactType = manifest.Config.MediaType
			}
		case documentIndex:
			index := document.index
			descriptor.Annotations = cloneStringMap(index.Annotations)
			descriptor.ArtifactType = index.ArtifactType
		}

		if len(config.artifactTypes) > 0 {
			if _, allowed := config.artifactTypes[descriptor.ArtifactType]; !allowed {
				continue
			}
		}
		descriptors = append(descriptors, descriptor)
	}

	return &Index{
		SchemaVersion: 2,
		MediaType:     MediaTypeImageIndex,
		Manifests:     descriptors,
	}, nil
}

// ReferrersJSON marshals a Referrers index response.
func ReferrersJSON(index *Index) ([]byte, error) {
	if index == nil {
		index = &Index{SchemaVersion: 2, MediaType: MediaTypeImageIndex, Manifests: []Descriptor{}}
	}
	if index.Manifests == nil {
		index.Manifests = []Descriptor{}
	}
	return json.Marshal(index)
}

// FallbackTag returns the legacy OCI referrers tag for a subject digest.
func FallbackTag(subject Digest) string {
	return subject.FallbackTag()
}

// SyncFallbackTag builds the current Referrers index, stores it as an image
// index, and binds the OCI fallback tag
// (<algorithm>-<encoded subject digest>) to it. This provides the tag-based
// fallback discovery semantics in addition to the dynamic Referrers API.
func (r *Registry) SyncFallbackTag(ctx context.Context, repository string, subject Digest) (Digest, error) {
	index, err := r.Referrers(ctx, repository, subject)
	if err != nil {
		return "", err
	}
	raw, err := ReferrersJSON(index)
	if err != nil {
		return "", err
	}
	indexDigest, err := r.PutManifest(ctx, repository, raw)
	if err != nil {
		return "", err
	}
	if _, err := r.Tag(ctx, repository, FallbackTag(subject), indexDigest); err != nil {
		return "", err
	}
	return indexDigest, nil
}

// FallbackReferrers resolves the fallback tag for a subject and returns the
// tagged image index. It optionally applies the same artifactType filter.
func (r *Registry) FallbackReferrers(ctx context.Context, repository string, subject Digest, options ...ReferrerOption) (*Index, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	tag := FallbackTag(subject)
	digest, ok := r.ResolveTag(repository, tag)
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrFallbackTagNotFound, tag)
	}
	raw, ok := r.GetManifestJSON(digest)
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrFallbackTagNotFound, tag)
	}
	var index Index
	if err := json.Unmarshal(raw, &index); err != nil {
		return nil, err
	}
	config := referrerConfig{}
	for _, option := range options {
		option(&config)
	}
	if len(config.artifactTypes) > 0 {
		filtered := make([]Descriptor, 0, len(index.Manifests))
		for _, descriptor := range index.Manifests {
			if _, allowed := config.artifactTypes[descriptor.ArtifactType]; allowed {
				filtered = append(filtered, descriptor)
			}
		}
		index.Manifests = filtered
	}
	return &index, nil
}
func cloneStringMap(input map[string]string) map[string]string {
	if len(input) == 0 {
		return nil
	}
	output := make(map[string]string, len(input))
	for key, value := range input {
		output[key] = value
	}
	return output
}
