package registry

import (
	"context"
	"fmt"
	"sort"
	"sync"
	"time"
)

// ObjectKind identifies the kind of content-addressed object.
type ObjectKind string

const (
	// ObjectBlob is a config, layer, signature payload, or generic blob.
	ObjectBlob ObjectKind = "blob"
	// ObjectManifest is an OCI image manifest or image index document.
	ObjectManifest ObjectKind = "manifest"
)

// Object is a content-addressed entry in the registry index.
type Object struct {
	Digest     Digest
	MediaType  string
	Kind       ObjectKind
	Size       int64
	Data       []byte
	CreatedAt  time.Time
	GraceUntil time.Time
}

// Repository is the repository-scoped metadata index.
type Repository struct {
	Name      string
	Tags      map[string]Digest
	Manifests map[Digest]struct{}
	Blobs     map[Digest]struct{}
}

// MountRequest describes a cross-repository blob mount authorization request.
type MountRequest struct {
	SourceRepository string
	TargetRepository string
	Digest           Digest
}

// MountAuthorizer decides whether a blob may be mounted between repositories.
// It is invoked after request validation and before any target reference is
// added. Returning an error denies the mount.
type MountAuthorizer func(MountRequest) error

// Option configures a Registry.
type Option func(*Registry)

// Registry is a concurrency-safe, embeddable OCI metadata and content index.
//
// The in-memory object store keeps exact bytes for tests and small embedded
// deployments. A server may instead use Object.Data as a metadata projection
// and supply its own blob backend; the graph, reference counting, referrers,
// and GC barriers remain the responsibility of this package.
type Registry struct {
	mu    sync.RWMutex
	gcMu  sync.Mutex
	now   func() time.Time
	grace time.Duration
	authz MountAuthorizer
	rev   uint64

	objects     map[Digest]*Object
	repos       map[string]*Repository
	subjectRefs map[Digest]map[Digest]struct{}
	indexChild  map[Digest]map[Digest]struct{}
	uploads     map[string]*UploadSession
}

// WithGraceWindow sets the untagged-object protection window used by GC.
// A non-negative duration is accepted; zero disables time-based grace.
func WithGraceWindow(duration time.Duration) Option {
	return func(registry *Registry) {
		if duration >= 0 {
			registry.grace = duration
		}
	}
}

// WithClock injects the clock used for grace windows and session timestamps.
func WithClock(now func() time.Time) Option {
	return func(registry *Registry) {
		if now != nil {
			registry.now = now
		}
	}
}

// WithMountAuthorizer installs a default permission checker for mounts.
func WithMountAuthorizer(authorizer MountAuthorizer) Option {
	return func(registry *Registry) {
		registry.authz = authorizer
	}
}

// NewRegistry creates an empty registry index.
func NewRegistry(options ...Option) *Registry {
	registry := &Registry{
		now:         time.Now,
		grace:       5 * time.Minute,
		objects:     make(map[Digest]*Object),
		repos:       make(map[string]*Repository),
		subjectRefs: make(map[Digest]map[Digest]struct{}),
		indexChild:  make(map[Digest]map[Digest]struct{}),
		uploads:     make(map[string]*UploadSession),
	}
	for _, option := range options {
		option(registry)
	}
	return registry
}

func (r *Registry) currentTime() time.Time {
	if r.now == nil {
		return time.Now()
	}
	return r.now()
}

func (r *Registry) ensureRepositoryLocked(name string) *Repository {
	repository, exists := r.repos[name]
	if !exists {
		repository = &Repository{
			Name:      name,
			Tags:      make(map[string]Digest),
			Manifests: make(map[Digest]struct{}),
			Blobs:     make(map[Digest]struct{}),
		}
		r.repos[name] = repository
	}
	return repository
}

// CreateRepository explicitly creates a repository. Existing repositories are
// returned without error.
func (r *Registry) CreateRepository(name string) error {
	if err := ValidateRepositoryName(name); err != nil {
		return err
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.ensureRepositoryLocked(name)
	r.rev++
	return nil
}

// RepositoryNames returns sorted repository names.
func (r *Registry) RepositoryNames() []string {
	r.mu.RLock()
	defer r.mu.RUnlock()
	names := make([]string, 0, len(r.repos))
	for name := range r.repos {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// RepositoryExists reports whether a repository has been created.
func (r *Registry) RepositoryExists(name string) bool {
	r.mu.RLock()
	defer r.mu.RUnlock()
	_, exists := r.repos[name]
	return exists
}

// PutBlob stores a content-addressed blob and adds a repository reference.
// The returned digest is the SHA-256 digest of data.
func (r *Registry) PutBlob(ctx context.Context, repository string, data []byte, mediaType ...string) (Digest, error) {
	if err := ctx.Err(); err != nil {
		return "", err
	}
	if err := ValidateRepositoryName(repository); err != nil {
		return "", err
	}
	digest := NewSHA256Digest(data)
	mt := MediaTypeOctetStream
	if len(mediaType) > 0 && mediaType[0] != "" {
		mt = mediaType[0]
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	repo := r.ensureRepositoryLocked(repository)
	if object, exists := r.objects[digest]; exists {
		if object.Kind != ObjectBlob {
			return "", fmt.Errorf("%w: digest %s is already stored as %s", ErrInvalidManifest, digest, object.Kind)
		}
		repo.Blobs[digest] = struct{}{}
		r.rev++
		return digest, nil
	}

	copied := append([]byte(nil), data...)
	now := r.currentTime()
	r.objects[digest] = &Object{
		Digest:     digest,
		MediaType:  mt,
		Kind:       ObjectBlob,
		Size:       int64(len(copied)),
		Data:       copied,
		CreatedAt:  now,
		GraceUntil: now.Add(r.grace),
	}
	repo.Blobs[digest] = struct{}{}
	r.rev++
	return digest, nil
}

// BlobData returns the shared in-memory bytes for a blob. Callers in a server
// should treat the returned slice as read-only.
func (r *Registry) BlobData(digest Digest) ([]byte, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	object, exists := r.objects[digest]
	if !exists || object.Kind != ObjectBlob {
		return nil, false
	}
	return object.Data, true
}

// HasBlob reports whether digest identifies a stored blob.
func (r *Registry) HasBlob(digest Digest) bool {
	r.mu.RLock()
	defer r.mu.RUnlock()
	object, exists := r.objects[digest]
	return exists && object.Kind == ObjectBlob
}

// RepositoryHasBlob reports a repository-level blob reference.
func (r *Registry) RepositoryHasBlob(repository string, digest Digest) bool {
	r.mu.RLock()
	defer r.mu.RUnlock()
	repo, exists := r.repos[repository]
	if !exists {
		return false
	}
	_, ok := repo.Blobs[digest]
	return ok
}

// BlobReferenceCount returns the number of repositories referencing a blob.
func (r *Registry) BlobReferenceCount(digest Digest) int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	count := 0
	for _, repo := range r.repos {
		if _, ok := repo.Blobs[digest]; ok {
			count++
		}
	}
	return count
}

// BlobRepositories returns sorted repository names referencing a blob.
func (r *Registry) BlobRepositories(digest Digest) []string {
	r.mu.RLock()
	defer r.mu.RUnlock()
	repositories := make([]string, 0)
	for name, repo := range r.repos {
		if _, ok := repo.Blobs[digest]; ok {
			repositories = append(repositories, name)
		}
	}
	sort.Strings(repositories)
	return repositories
}

// MountBlob performs a cross-repository blob mount. After authorization, it
// adds one target-repository reference to the existing content object. The
// underlying bytes are not copied.
func (r *Registry) MountBlob(ctx context.Context, targetRepository, sourceRepository string, digest Digest, authorizer MountAuthorizer) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	if err := ValidateRepositoryName(targetRepository); err != nil {
		return err
	}
	if err := ValidateRepositoryName(sourceRepository); err != nil {
		return err
	}
	if err := digest.Validate(); err != nil {
		return err
	}

	r.mu.Lock()
	defer r.mu.Unlock()

	source, exists := r.repos[sourceRepository]
	if !exists {
		return fmt.Errorf("%w: source %q", ErrRepositoryNotFound, sourceRepository)
	}
	object, exists := r.objects[digest]
	if !exists || object.Kind != ObjectBlob {
		return fmt.Errorf("%w: %s", ErrBlobNotFound, digest)
	}
	if _, exists := source.Blobs[digest]; !exists {
		return fmt.Errorf("%w: source repository %q does not reference %s", ErrBlobNotFound, sourceRepository, digest)
	}

	check := authorizer
	if check == nil {
		check = r.authz
	}
	request := MountRequest{
		SourceRepository: sourceRepository,
		TargetRepository: targetRepository,
		Digest:           digest,
	}
	if check != nil {
		if err := check(request); err != nil {
			return &MountError{Request: request, Err: err}
		}
	}

	target := r.ensureRepositoryLocked(targetRepository)
	if _, alreadyMounted := target.Blobs[digest]; alreadyMounted {
		return nil
	}
	target.Blobs[digest] = struct{}{}
	r.rev++
	return nil
}

// PutManifest validates and stores an OCI manifest or index document. The
// digest is computed over the exact uploaded JSON bytes. Relationship indexes
// for nested indexes and subject referrers are updated atomically.
func (r *Registry) PutManifest(ctx context.Context, repository string, raw []byte) (Digest, error) {
	if err := ctx.Err(); err != nil {
		return "", err
	}
	if err := ValidateRepositoryName(repository); err != nil {
		return "", err
	}
	if len(raw) == 0 {
		return "", fmt.Errorf("%w: empty document", ErrInvalidManifest)
	}
	document, err := parseDocument(raw)
	if err != nil {
		return "", err
	}
	digest := NewSHA256Digest(raw)

	r.mu.Lock()
	defer r.mu.Unlock()
	repo := r.ensureRepositoryLocked(repository)

	if object, exists := r.objects[digest]; exists {
		if object.Kind != ObjectManifest {
			return "", fmt.Errorf("%w: digest %s is already stored as %s", ErrInvalidManifest, digest, object.Kind)
		}
		repo.Manifests[digest] = struct{}{}
		if err := r.indexDocumentLocked(digest, raw, document); err != nil {
			return "", err
		}
		r.rev++
		return digest, nil
	}

	mediaType := MediaTypeImageManifest
	if document.kind == documentIndex {
		mediaType = MediaTypeImageIndex
		if document.index.MediaType != "" {
			mediaType = document.index.MediaType
		}
	} else if document.manifest.MediaType != "" {
		mediaType = document.manifest.MediaType
	}

	copied := append([]byte(nil), raw...)
	now := r.currentTime()
	r.objects[digest] = &Object{
		Digest:     digest,
		MediaType:  mediaType,
		Kind:       ObjectManifest,
		Size:       int64(len(copied)),
		Data:       copied,
		CreatedAt:  now,
		GraceUntil: now.Add(r.grace),
	}
	repo.Manifests[digest] = struct{}{}
	if err := r.indexDocumentLocked(digest, raw, document); err != nil {
		delete(r.objects, digest)
		delete(repo.Manifests, digest)
		return "", err
	}
	r.rev++
	return digest, nil
}

// GetManifestJSON returns the exact stored manifest bytes.
func (r *Registry) GetManifestJSON(digest Digest) ([]byte, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	object, exists := r.objects[digest]
	if !exists || object.Kind != ObjectManifest {
		return nil, false
	}
	return object.Data, true
}

// HasManifest reports whether a manifest or index digest exists.
func (r *Registry) HasManifest(digest Digest) bool {
	r.mu.RLock()
	defer r.mu.RUnlock()
	object, exists := r.objects[digest]
	return exists && object.Kind == ObjectManifest
}

// ManifestInfo returns immutable metadata for a manifest object.
func (r *Registry) ManifestInfo(digest Digest) (Object, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	object, exists := r.objects[digest]
	if !exists || object.Kind != ObjectManifest {
		return Object{}, false
	}
	return *object, true
}

// ListManifests returns sorted manifest digests known in a repository.
func (r *Registry) ListManifests(repository string) []Digest {
	r.mu.RLock()
	defer r.mu.RUnlock()
	repo, exists := r.repos[repository]
	if !exists {
		return nil
	}
	digests := make([]Digest, 0, len(repo.Manifests))
	for digest := range repo.Manifests {
		digests = append(digests, digest)
	}
	sort.Slice(digests, func(i, j int) bool { return digests[i] < digests[j] })
	return digests
}

// Tag binds a tag name to a manifest digest in a repository. A previous binding
// is replaced and returned. Tag operations never delete content.
func (r *Registry) Tag(ctx context.Context, repository, tag string, digest Digest) (Digest, error) {
	if err := ctx.Err(); err != nil {
		return "", err
	}
	if err := ValidateRepositoryName(repository); err != nil {
		return "", err
	}
	if err := ValidateTag(tag); err != nil {
		return "", err
	}
	if err := digest.Validate(); err != nil {
		return "", err
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	object, exists := r.objects[digest]
	if !exists || object.Kind != ObjectManifest {
		return "", fmt.Errorf("%w: %s", ErrManifestNotFound, digest)
	}
	repo := r.ensureRepositoryLocked(repository)
	repo.Manifests[digest] = struct{}{}
	previous := repo.Tags[tag]
	repo.Tags[tag] = digest
	r.rev++
	return previous, nil
}

// ResolveTag returns the digest bound to a tag.
func (r *Registry) ResolveTag(repository, tag string) (Digest, bool) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	repo, exists := r.repos[repository]
	if !exists {
		return "", false
	}
	digest, ok := repo.Tags[tag]
	return digest, ok
}

// ListTags returns sorted tag names for a repository.
func (r *Registry) ListTags(repository string) []string {
	r.mu.RLock()
	defer r.mu.RUnlock()
	repo, exists := r.repos[repository]
	if !exists {
		return nil
	}
	tags := make([]string, 0, len(repo.Tags))
	for tag := range repo.Tags {
		tags = append(tags, tag)
	}
	sort.Strings(tags)
	return tags
}

// DeleteTag removes only the tag-to-digest binding. The manifest and all
// referenced blobs remain available until GC determines they are unreachable.
func (r *Registry) DeleteTag(ctx context.Context, repository, tag string) (Digest, bool, error) {
	if err := ctx.Err(); err != nil {
		return "", false, err
	}
	if err := ValidateRepositoryName(repository); err != nil {
		return "", false, err
	}
	if err := ValidateTag(tag); err != nil {
		return "", false, err
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	repo, exists := r.repos[repository]
	if !exists {
		return "", false, fmt.Errorf("%w: %q", ErrRepositoryNotFound, repository)
	}
	digest, ok := repo.Tags[tag]
	if !ok {
		return "", false, nil
	}
	delete(repo.Tags, tag)
	r.rev++
	return digest, true, nil
}

// DeleteManifestOptions controls safe manifest deletion.
type DeleteManifestOptions struct {
	Cascade bool
}

// DeleteManifestOption configures DeleteManifest.
type DeleteManifestOption func(*DeleteManifestOptions)

// WithCascadeDelete permits deleting a manifest and the chain of image indexes
// that directly or transitively reference it.
func WithCascadeDelete() DeleteManifestOption {
	return func(options *DeleteManifestOptions) {
		options.Cascade = true
	}
}

// RemovedTag records a tag binding removed during manifest/cascade deletion.
type RemovedTag struct {
	Repository string
	Tag        string
	Digest     Digest
}

// DeleteManifestResult describes a safe manifest deletion.
type DeleteManifestResult struct {
	Requested   Digest
	Deleted     []Digest
	RemovedTags []RemovedTag
	Cascade     bool
}

// DeleteManifest removes a manifest digest from a repository index. Without
// cascade, it rejects deletion when a repository image index still references
// the manifest. Cascade removes the upward index reference chain and affected
// tag bindings. Blob bytes are never deleted directly by this operation; GC
// reclaims unreachable content.
func (r *Registry) DeleteManifest(ctx context.Context, repository string, digest Digest, options ...DeleteManifestOption) (*DeleteManifestResult, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if err := ValidateRepositoryName(repository); err != nil {
		return nil, err
	}
	if err := digest.Validate(); err != nil {
		return nil, err
	}

	config := DeleteManifestOptions{}
	for _, option := range options {
		option(&config)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	repo, exists := r.repos[repository]
	if !exists {
		return nil, fmt.Errorf("%w: %q", ErrRepositoryNotFound, repository)
	}
	object, exists := r.objects[digest]
	if !exists || object.Kind != ObjectManifest {
		return nil, fmt.Errorf("%w: %s", ErrManifestNotFound, digest)
	}
	if _, exists := repo.Manifests[digest]; !exists {
		return nil, fmt.Errorf("%w: %s in repository %q", ErrManifestNotFound, digest, repository)
	}

	parents := r.indexParentsInRepositoryLocked(digest, repo)
	if len(parents) > 0 && !config.Cascade {
		return nil, &ManifestReferenceError{Digest: digest, Parents: parents}
	}

	toDelete := map[Digest]struct{}{digest: {}}
	queue := []Digest{digest}
	for len(queue) > 0 {
		current := queue[0]
		queue = queue[1:]
		for _, parent := range r.indexParentsInRepositoryLocked(current, repo) {
			if _, seen := toDelete[parent]; seen {
				continue
			}
			toDelete[parent] = struct{}{}
			queue = append(queue, parent)
		}
	}

	result := &DeleteManifestResult{Requested: digest, Cascade: config.Cascade}
	for deletedDigest := range toDelete {
		result.Deleted = append(result.Deleted, deletedDigest)
		delete(repo.Manifests, deletedDigest)
		for tag, taggedDigest := range repo.Tags {
			if taggedDigest == deletedDigest {
				result.RemovedTags = append(result.RemovedTags, RemovedTag{
					Repository: repository,
					Tag:        tag,
					Digest:     taggedDigest,
				})
				delete(repo.Tags, tag)
			}
		}
		if r.manifestHasOtherRepositoryOwnersLocked(deletedDigest, repository) {
			continue
		}
		delete(r.objects, deletedDigest)
		r.removeDocumentGraphLocked(deletedDigest)
	}

	sort.Slice(result.Deleted, func(i, j int) bool { return result.Deleted[i] < result.Deleted[j] })
	sort.Slice(result.RemovedTags, func(i, j int) bool {
		if result.RemovedTags[i].Tag != result.RemovedTags[j].Tag {
			return result.RemovedTags[i].Tag < result.RemovedTags[j].Tag
		}
		return result.RemovedTags[i].Repository < result.RemovedTags[j].Repository
	})
	r.rev++
	return result, nil
}

func (r *Registry) indexParentsInRepositoryLocked(child Digest, repo *Repository) []Digest {
	parents := make([]Digest, 0)
	for parent, children := range r.indexChild {
		if _, referenced := children[child]; !referenced {
			continue
		}
		if _, inRepository := repo.Manifests[parent]; !inRepository {
			continue
		}
		if object, exists := r.objects[parent]; exists && object.Kind == ObjectManifest {
			parents = append(parents, parent)
		}
	}
	sort.Slice(parents, func(i, j int) bool { return parents[i] < parents[j] })
	return parents
}

func (r *Registry) manifestHasOtherRepositoryOwnersLocked(digest Digest, excluding string) bool {
	for name, repository := range r.repos {
		if name == excluding {
			continue
		}
		if _, ok := repository.Manifests[digest]; ok {
			return true
		}
	}
	return false
}

func (r *Registry) indexDocumentLocked(digest Digest, raw []byte, document *parsedDocument) error {
	if document == nil {
		parsed, err := parseDocument(raw)
		if err != nil {
			return err
		}
		document = parsed
	}
	if document.kind == documentIndex {
		children := make(map[Digest]struct{}, len(document.index.Manifests))
		for _, descriptor := range document.index.Manifests {
			children[descriptor.Digest] = struct{}{}
		}
		r.indexChild[digest] = children
		if document.index.Subject != nil {
			r.addSubjectReferenceLocked(document.index.Subject.Digest, digest)
		}
		return nil
	}
	if document.manifest.Subject != nil {
		r.addSubjectReferenceLocked(document.manifest.Subject.Digest, digest)
	}
	return nil
}

func (r *Registry) addSubjectReferenceLocked(subject, referrer Digest) {
	references, exists := r.subjectRefs[subject]
	if !exists {
		references = make(map[Digest]struct{})
		r.subjectRefs[subject] = references
	}
	references[referrer] = struct{}{}
}

func (r *Registry) removeDocumentGraphLocked(digest Digest) {
	delete(r.indexChild, digest)
	for _, children := range r.indexChild {
		delete(children, digest)
	}
	delete(r.subjectRefs, digest)
	for _, references := range r.subjectRefs {
		delete(references, digest)
	}
}
