package registry

import (
	"encoding/json"
	"fmt"
)

const (
	// MediaTypeImageManifest is the OCI 1.1 image manifest media type.
	MediaTypeImageManifest = "application/vnd.oci.image.manifest.v1+json"
	// MediaTypeImageIndex is the OCI 1.1 image index media type.
	MediaTypeImageIndex = "application/vnd.oci.image.index.v1+json"
	// MediaTypeImageConfig is the OCI image config media type.
	MediaTypeImageConfig = "application/vnd.oci.image.config.v1+json"
	// MediaTypeLayerTarGzip is the common gzip-compressed layer media type.
	MediaTypeLayerTarGzip = "application/vnd.oci.image.layer.v1.tar+gzip"
	// MediaTypeLayerTar is the uncompressed layer media type.
	MediaTypeLayerTar = "application/vnd.oci.image.layer.v1.tar"
	// MediaTypeOctetStream is used for uploads without a declared media type.
	MediaTypeOctetStream = "application/octet-stream"
)

// Descriptor is an OCI content descriptor.
type Descriptor struct {
	MediaType    string            `json:"mediaType,omitempty"`
	Digest       Digest            `json:"digest"`
	Size         int64             `json:"size"`
	URLs         []string          `json:"urls,omitempty"`
	Annotations  map[string]string `json:"annotations,omitempty"`
	Data         []byte            `json:"data,omitempty"`
	ArtifactType string            `json:"artifactType,omitempty"`
	Platform     *Platform         `json:"platform,omitempty"`
}

// Platform describes the execution platform for an index entry.
type Platform struct {
	Architecture string   `json:"architecture"`
	OS           string   `json:"os"`
	OSVersion    string   `json:"os.version,omitempty"`
	OSFeatures   []string `json:"os.features,omitempty"`
	Variant      string   `json:"variant,omitempty"`
	Features     []string `json:"features,omitempty"`
}

// Manifest is an OCI image manifest or a 1.1 artifact manifest.
type Manifest struct {
	SchemaVersion int               `json:"schemaVersion"`
	MediaType     string            `json:"mediaType,omitempty"`
	Config        *Descriptor       `json:"config,omitempty"`
	Layers        []Descriptor      `json:"layers,omitempty"`
	Subject       *Descriptor       `json:"subject,omitempty"`
	ArtifactType  string            `json:"artifactType,omitempty"`
	Annotations   map[string]string `json:"annotations,omitempty"`
}

// Index is an OCI image index and is also the response body for the
// Referrers API.
type Index struct {
	SchemaVersion int               `json:"schemaVersion"`
	MediaType     string            `json:"mediaType,omitempty"`
	Manifests     []Descriptor      `json:"manifests"`
	Subject       *Descriptor       `json:"subject,omitempty"`
	ArtifactType  string            `json:"artifactType,omitempty"`
	Annotations   map[string]string `json:"annotations,omitempty"`
}

// ReferrerIndex is the OCI Referrers list representation.
type ReferrerIndex = Index

type documentKind string

const (
	documentManifest documentKind = "manifest"
	documentIndex    documentKind = "index"
)

type parsedDocument struct {
	kind     documentKind
	manifest *Manifest
	index    *Index
}

func parseDocument(raw []byte) (*parsedDocument, error) {
	var fields map[string]json.RawMessage
	if err := json.Unmarshal(raw, &fields); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidManifest, err)
	}

	var header struct {
		SchemaVersion int    `json:"schemaVersion"`
		MediaType     string `json:"mediaType"`
	}
	if err := json.Unmarshal(raw, &header); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidManifest, err)
	}
	if header.SchemaVersion != 2 {
		return nil, fmt.Errorf("%w: schemaVersion must be 2", ErrInvalidManifest)
	}

	_, hasManifests := fields["manifests"]
	if hasManifests || header.MediaType == MediaTypeImageIndex {
		var index Index
		if err := json.Unmarshal(raw, &index); err != nil {
			return nil, fmt.Errorf("%w: %v", ErrInvalidManifest, err)
		}
		if index.SchemaVersion != 2 {
			return nil, fmt.Errorf("%w: index schemaVersion must be 2", ErrInvalidManifest)
		}
		if err := validateDescriptors(index.Manifests); err != nil {
			return nil, err
		}
		if index.Subject != nil {
			if err := validateDescriptor(*index.Subject); err != nil {
				return nil, err
			}
		}
		return &parsedDocument{kind: documentIndex, index: &index}, nil
	}

	var manifest Manifest
	if err := json.Unmarshal(raw, &manifest); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidManifest, err)
	}
	if err := validateDescriptorPtr(manifest.Config); err != nil {
		return nil, err
	}
	if err := validateDescriptors(manifest.Layers); err != nil {
		return nil, err
	}
	if err := validateDescriptorPtr(manifest.Subject); err != nil {
		return nil, err
	}
	return &parsedDocument{kind: documentManifest, manifest: &manifest}, nil
}

func validateDescriptors(descriptors []Descriptor) error {
	for i := range descriptors {
		if err := validateDescriptor(descriptors[i]); err != nil {
			return err
		}
	}
	return nil
}

func validateDescriptorPtr(descriptor *Descriptor) error {
	if descriptor == nil {
		return nil
	}
	return validateDescriptor(*descriptor)
}

func validateDescriptor(descriptor Descriptor) error {
	if err := descriptor.Digest.Validate(); err != nil {
		return fmt.Errorf("%w: descriptor has invalid digest: %v", ErrInvalidManifest, err)
	}
	if descriptor.Size < 0 {
		return fmt.Errorf("%w: descriptor %s has negative size", ErrInvalidManifest, descriptor.Digest)
	}
	return nil
}
