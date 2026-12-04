package registry

import (
	"errors"
	"fmt"
)

var (
	// ErrInvalidDigest is returned when a digest is not valid SHA-256.
	ErrInvalidDigest = errors.New("registry: invalid digest")
	// ErrInvalidTag is returned when a tag does not match OCI tag grammar.
	ErrInvalidTag = errors.New("registry: invalid tag")
	// ErrInvalidRepositoryName is returned for an invalid repository name.
	ErrInvalidRepositoryName = errors.New("registry: invalid repository name")
	// ErrInvalidManifest is returned when manifest JSON or OCI fields are invalid.
	ErrInvalidManifest = errors.New("registry: invalid manifest")
	// ErrDigestMismatch is returned when uploaded bytes do not match a digest.
	ErrDigestMismatch = errors.New("registry: digest mismatch")
	// ErrRepositoryNotFound is returned when a repository does not exist.
	ErrRepositoryNotFound = errors.New("registry: repository not found")
	// ErrManifestNotFound is returned when a manifest digest is absent.
	ErrManifestNotFound = errors.New("registry: manifest not found")
	// ErrBlobNotFound is returned when a blob digest is absent or is not a blob.
	ErrBlobNotFound = errors.New("registry: blob not found")
	// ErrUploadNotFound is returned for an unknown upload session.
	ErrUploadNotFound = errors.New("registry: upload session not found")
	// ErrUploadClosed is returned when writing/completing a closed session.
	ErrUploadClosed = errors.New("registry: upload session is closed")
	// ErrManifestReferenced is the base error for index reference guards.
	ErrManifestReferenced = errors.New("registry: manifest is referenced by an image index")
	// ErrMountDenied is returned by a mount permission authorizer.
	ErrMountDenied = errors.New("registry: cross-repository mount denied")
	// ErrFallbackTagNotFound is returned when a fallback tag has no binding.
	ErrFallbackTagNotFound = errors.New("registry: referrers fallback tag not found")
	// ErrGCContention is returned internally if a GC snapshot repeatedly races.
	ErrGCContention = errors.New("registry: GC mark snapshot contended")
)

// ManifestReferenceError describes index documents that prevent deletion.
type ManifestReferenceError struct {
	Digest  Digest
	Parents []Digest
}

func (e *ManifestReferenceError) Error() string {
	return fmt.Sprintf("%s: %s is referenced by indexes %v; enable cascade deletion to remove the index chain",
		ErrManifestReferenced.Error(), e.Digest, e.Parents)
}

// Is allows errors.Is(err, ErrManifestReferenced).
func (e *ManifestReferenceError) Is(target error) bool {
	return target == ErrManifestReferenced
}

// MountError wraps an authorizer rejection with request context.
type MountError struct {
	Request MountRequest
	Err     error
}

func (e *MountError) Error() string {
	return fmt.Sprintf("mount %s -> %s digest %s: %v", e.Request.SourceRepository, e.Request.TargetRepository, e.Request.Digest, e.Err)
}

func (e *MountError) Unwrap() error {
	return e.Err
}
