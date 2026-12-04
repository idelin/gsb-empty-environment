package registry

import (
	"context"
	"sort"
	"time"
)

// Color is the tri-color marking state of an object during GC.
type Color uint8

const (
	// ColorWhite objects were not reached by the mark closure and are sweep
	// candidates after protection checks.
	ColorWhite Color = iota
	// ColorGray objects are discovered but still have outgoing edges to scan.
	ColorGray
	// ColorBlack objects are fully scanned and part of the live closure.
	ColorBlack
)

// String returns the color name.
func (c Color) String() string {
	switch c {
	case ColorGray:
		return "gray"
	case ColorBlack:
		return "black"
	default:
		return "white"
	}
}

// TagReference identifies a tag binding encountered as a GC root.
type TagReference struct {
	Repository string
	Tag        string
	Digest     Digest
}

// MarkReport is the result of the mark phase.
type MarkReport struct {
	Revision         uint64
	MarkedAt         time.Time
	Roots            []Digest
	Colors           map[Digest]Color
	Live             map[Digest]struct{}
	ProtectedUploads []string
	ProtectedGrace   []Digest
	DanglingTags     []TagReference
}

// GCReport describes one complete mark-sweep run.
type GCReport struct {
	Mark                        *MarkReport
	Attempts                    int
	SweptAt                     time.Time
	Deleted                     []Digest
	DeletedBlobs                []Digest
	DeletedManifests            []Digest
	RemovedRepositoryReferences int
}

// RunGC performs an online two-phase tri-color mark-and-sweep.
//
// The mark phase takes an RLock and snapshots the current graph. The sweep
// phase acquires the write lock and commits only if the registry revision
// has not changed since the snapshot. A concurrent push, tag change, mount,
// upload completion, or deletion causes a consistent retry rather than a
// stale sweep. Active upload sessions and unexpired grace windows are roots.
func (r *Registry) RunGC(ctx context.Context) (*GCReport, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}

	r.gcMu.Lock()
	defer r.gcMu.Unlock()

	for attempts := 1; ; attempts++ {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		mark, err := r.markSnapshot(ctx)
		if err != nil {
			return nil, err
		}

		r.mu.Lock()
		if r.rev == mark.Revision {
			report := r.sweepLocked(mark, attempts)
			r.mu.Unlock()
			return report, nil
		}
		r.mu.Unlock()
	}
}

func (r *Registry) markSnapshot(ctx context.Context) (*MarkReport, error) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.markLocked(ctx, r.currentTime())
}

func (r *Registry) markLocked(ctx context.Context, now time.Time) (*MarkReport, error) {
	report := &MarkReport{
		Revision: r.rev,
		MarkedAt: now,
		Colors:   make(map[Digest]Color, len(r.objects)),
		Live:     make(map[Digest]struct{}),
	}
	for digest := range r.objects {
		report.Colors[digest] = ColorWhite
	}

	rootSet := make(map[Digest]struct{})
	addRoot := func(digest Digest) {
		if digest == "" {
			return
		}
		rootSet[digest] = struct{}{}
	}

	repositoryNames := make([]string, 0, len(r.repos))
	for name := range r.repos {
		repositoryNames = append(repositoryNames, name)
	}
	sort.Strings(repositoryNames)
	for _, name := range repositoryNames {
		repo := r.repos[name]
		tags := make([]string, 0, len(repo.Tags))
		for tag := range repo.Tags {
			tags = append(tags, tag)
		}
		sort.Strings(tags)
		for _, tag := range tags {
			digest := repo.Tags[tag]
			addRoot(digest)
			if _, exists := r.objects[digest]; !exists {
				report.DanglingTags = append(report.DanglingTags, TagReference{
					Repository: name,
					Tag:        tag,
					Digest:     digest,
				})
			}
		}
	}

	for digest, object := range r.objects {
		if object.GraceUntil.After(now) {
			addRoot(digest)
			report.ProtectedGrace = append(report.ProtectedGrace, digest)
		}
	}
	sort.Slice(report.ProtectedGrace, func(i, j int) bool {
		return report.ProtectedGrace[i] < report.ProtectedGrace[j]
	})

	uploadIDs := make([]string, 0, len(r.uploads))
	for id := range r.uploads {
		uploadIDs = append(uploadIDs, id)
	}
	sort.Strings(uploadIDs)
	for _, id := range uploadIDs {
		info := r.uploads[id].Info()
		if info.Status == UploadActive {
			report.ProtectedUploads = append(report.ProtectedUploads, id)
		}
	}

	report.Roots = make([]Digest, 0, len(rootSet))
	for digest := range rootSet {
		if _, exists := r.objects[digest]; exists {
			report.Roots = append(report.Roots, digest)
		}
	}
	sort.Slice(report.Roots, func(i, j int) bool { return report.Roots[i] < report.Roots[j] })

	queue := make([]Digest, 0, len(report.Roots))
	for _, root := range report.Roots {
		if report.Colors[root] == ColorWhite {
			report.Colors[root] = ColorGray
			queue = append(queue, root)
		}
	}
	sort.Slice(queue, func(i, j int) bool { return queue[i] < queue[j] })

	for len(queue) > 0 {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		digest := queue[0]
		queue = queue[1:]
		if report.Colors[digest] == ColorBlack {
			continue
		}
		neighbors, err := r.neighborsLocked(digest)
		if err != nil {
			return nil, err
		}
		for _, neighbor := range neighbors {
			if _, exists := r.objects[neighbor]; !exists {
				continue
			}
			if report.Colors[neighbor] == ColorWhite {
				report.Colors[neighbor] = ColorGray
				queue = append(queue, neighbor)
			}
		}
		report.Colors[digest] = ColorBlack
		report.Live[digest] = struct{}{}
	}

	return report, nil
}

// neighborsLocked returns outgoing structural references plus incoming
// subject referrers. The subject edge is traversed in both directions:
// a live subject reaches its attached signatures/SBOMs through the reverse
// referrer index, and a live referrer reaches its subject through its
// forward subject descriptor.
func (r *Registry) neighborsLocked(digest Digest) ([]Digest, error) {
	object, exists := r.objects[digest]
	if !exists || object.Kind == ObjectBlob {
		return nil, nil
	}

	document, err := parseDocument(object.Data)
	if err != nil {
		return nil, err
	}
	neighbors := make([]Digest, 0)
	if document.kind == documentIndex {
		for _, descriptor := range document.index.Manifests {
			neighbors = append(neighbors, descriptor.Digest)
		}
		if document.index.Subject != nil {
			neighbors = append(neighbors, document.index.Subject.Digest)
		}
	} else {
		manifest := document.manifest
		if manifest.Config != nil {
			neighbors = append(neighbors, manifest.Config.Digest)
		}
		for _, layer := range manifest.Layers {
			neighbors = append(neighbors, layer.Digest)
		}
		if manifest.Subject != nil {
			neighbors = append(neighbors, manifest.Subject.Digest)
		}
	}

	for referrer := range r.subjectRefs[digest] {
		neighbors = append(neighbors, referrer)
	}

	unique := make(map[Digest]struct{}, len(neighbors))
	result := make([]Digest, 0, len(neighbors))
	for _, neighbor := range neighbors {
		if _, seen := unique[neighbor]; seen {
			continue
		}
		unique[neighbor] = struct{}{}
		result = append(result, neighbor)
	}
	sort.Slice(result, func(i, j int) bool { return result[i] < result[j] })
	return result, nil
}

func (r *Registry) sweepLocked(mark *MarkReport, attempts int) *GCReport {
	now := r.currentTime()
	report := &GCReport{
		Mark:     mark,
		Attempts: attempts,
		SweptAt:  now,
	}

	for digest, color := range mark.Colors {
		if color != ColorWhite {
			continue
		}
		object, exists := r.objects[digest]
		if !exists {
			continue
		}
		// Defense in depth: the mark snapshot already includes the grace
		// root set, but never sweep an object whose protection is still live.
		if object.GraceUntil.After(now) {
			continue
		}

		for _, repository := range r.repos {
			if _, ok := repository.Blobs[digest]; ok {
				delete(repository.Blobs, digest)
				report.RemovedRepositoryReferences++
			}
			if _, ok := repository.Manifests[digest]; ok {
				delete(repository.Manifests, digest)
				report.RemovedRepositoryReferences++
			}
		}

		delete(r.objects, digest)
		r.removeDocumentGraphLocked(digest)
		report.Deleted = append(report.Deleted, digest)
		if object.Kind == ObjectBlob {
			report.DeletedBlobs = append(report.DeletedBlobs, digest)
		} else {
			report.DeletedManifests = append(report.DeletedManifests, digest)
		}
	}

	sort.Slice(report.Deleted, func(i, j int) bool { return report.Deleted[i] < report.Deleted[j] })
	sort.Slice(report.DeletedBlobs, func(i, j int) bool { return report.DeletedBlobs[i] < report.DeletedBlobs[j] })
	sort.Slice(report.DeletedManifests, func(i, j int) bool { return report.DeletedManifests[i] < report.DeletedManifests[j] })
	r.rev++
	return report
}
