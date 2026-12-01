package xdsdelta

import (
	"fmt"
	"hash/fnv"
	"sort"
	"strconv"
	"strings"
	"sync"
)

// ConfigGraph is the process-wide, concurrency-safe global configuration graph.
// It stores current resource versions and the cross-type dependency edges used
// by the Reference Integrity fence.
type ConfigGraph struct {
	mu        sync.RWMutex
	revision  uint64
	resources map[Ref]Resource
	reverse   map[Ref]map[Ref]struct{}
}

// NewConfigGraph creates an empty graph.
func NewConfigGraph() *ConfigGraph {
	return &ConfigGraph{
		resources: make(map[Ref]Resource),
		reverse:   make(map[Ref]map[Ref]struct{}),
	}
}

// Put inserts or replaces a resource and updates dependency reverse indexes.
func (g *ConfigGraph) Put(resource Resource) (bool, error) {
	if !resource.Type.Valid() {
		return false, fmt.Errorf("unsupported resource type %q", resource.Type)
	}
	if strings.TrimSpace(resource.Name) == "" {
		return false, fmt.Errorf("resource name is required for %s", resource.Type)
	}
	if strings.TrimSpace(resource.Version) == "" {
		return false, fmt.Errorf("resource version is required for %s/%s", resource.Type, resource.Name)
	}
	resource = resource.Clone()
	key := resource.Ref()

	g.mu.Lock()
	defer g.mu.Unlock()

	_, existed := g.resources[key]
	if old, ok := g.resources[key]; ok {
		for _, dependency := range old.Dependencies {
			g.removeReverseEdgeLocked(dependency.Ref, key)
		}
	}
	g.resources[key] = resource
	for _, dependency := range resource.Dependencies {
		g.addReverseEdgeLocked(dependency.Ref, key)
	}
	g.revision++
	return !existed, nil
}

// Delete removes a resource and its outgoing dependency edges.
func (g *ConfigGraph) Delete(ref Ref) bool {
	g.mu.Lock()
	defer g.mu.Unlock()

	resource, ok := g.resources[ref]
	if !ok {
		return false
	}
	for _, dependency := range resource.Dependencies {
		g.removeReverseEdgeLocked(dependency.Ref, ref)
	}
	delete(g.resources, ref)
	g.revision++
	return true
}

// Get returns a defensive copy of a resource.
func (g *ConfigGraph) Get(ref Ref) (Resource, bool) {
	g.mu.RLock()
	defer g.mu.RUnlock()
	resource, ok := g.resources[ref]
	if !ok {
		return Resource{}, false
	}
	return resource.Clone(), true
}

// Revision returns the monotonic graph mutation revision.
func (g *ConfigGraph) Revision() uint64 {
	g.mu.RLock()
	defer g.mu.RUnlock()
	return g.revision
}

// Dependents returns direct resources that reference ref.
func (g *ConfigGraph) Dependents(ref Ref) []Ref {
	g.mu.RLock()
	defer g.mu.RUnlock()
	result := make([]Ref, 0, len(g.reverse[ref]))
	for dependent := range g.reverse[ref] {
		result = append(result, dependent)
	}
	sortRefs(result)
	return result
}

// Snapshot returns an immutable point-in-time copy used by planners.
func (g *ConfigGraph) Snapshot() GraphSnapshot {
	g.mu.RLock()
	defer g.mu.RUnlock()

	resources := make(map[Ref]Resource, len(g.resources))
	for key, resource := range g.resources {
		resources[key] = resource.Clone()
	}
	return GraphSnapshot{Revision: g.revision, Resources: resources}
}

func (g *ConfigGraph) addReverseEdgeLocked(dependency Ref, dependent Ref) {
	edges, ok := g.reverse[dependency]
	if !ok {
		edges = make(map[Ref]struct{})
		g.reverse[dependency] = edges
	}
	edges[dependent] = struct{}{}
}

func (g *ConfigGraph) removeReverseEdgeLocked(dependency Ref, dependent Ref) {
	edges, ok := g.reverse[dependency]
	if !ok {
		return
	}
	delete(edges, dependent)
	if len(edges) == 0 {
		delete(g.reverse, dependency)
	}
}

// GraphSnapshot is an immutable graph view.
type GraphSnapshot struct {
	Revision  uint64
	Resources map[Ref]Resource
}

// Get returns a resource from the snapshot.
func (s GraphSnapshot) Get(ref Ref) (Resource, bool) {
	resource, ok := s.Resources[ref]
	return resource, ok
}

// TypeResources returns all resources of one type sorted by name.
func (s GraphSnapshot) TypeResources(t ResourceType) []Resource {
	var result []Resource
	for _, resource := range s.Resources {
		if resource.Type == t {
			result = append(result, resource)
		}
	}
	sort.Slice(result, func(i, j int) bool { return result[i].Name < result[j].Name })
	return result
}

// CheckIntegrity traverses all roots and their transitive dependencies. It
// reports missing resources and exact pinned-version mismatches.
func (s GraphSnapshot) CheckIntegrity(requested []Ref) IntegrityReport {
	report := IntegrityReport{Requested: append([]Ref(nil), requested...)}
	sortRefs(report.Requested)

	closure := make(map[Ref]Resource)
	visited := make(map[Ref]bool)
	missing := make(map[MissingDependency]struct{})
	queue := append([]Ref(nil), requested...)

	for len(queue) > 0 {
		current := queue[0]
		queue = queue[1:]
		if visited[current] {
			continue
		}
		visited[current] = true

		resource, ok := s.Resources[current]
		if !ok {
			missing[MissingDependency{
				Dependency: current,
				Reason:     "missing",
			}] = struct{}{}
			continue
		}
		closure[current] = resource

		for _, dependency := range resource.Dependencies {
			dependencyRef := dependency.Ref
			target, exists := s.Resources[dependencyRef]
			if !exists {
				missing[MissingDependency{
					Dependent:       resource.Ref(),
					Dependency:      dependencyRef,
					RequiredVersion: dependency.Version,
					Reason:          "missing",
				}] = struct{}{}
				continue
			}
			if dependency.Version != "" && target.Version != dependency.Version {
				missing[MissingDependency{
					Dependent:       resource.Ref(),
					Dependency:      dependencyRef,
					RequiredVersion: dependency.Version,
					ActualVersion:   target.Version,
					Reason:          "version_mismatch",
				}] = struct{}{}
			}
			if !visited[dependencyRef] {
				queue = append(queue, dependencyRef)
			}
		}
	}

	report.Closure = make([]Ref, 0, len(closure))
	for ref := range closure {
		report.Closure = append(report.Closure, ref)
	}
	sortRefs(report.Closure)

	report.Missing = make([]MissingDependency, 0, len(missing))
	for item := range missing {
		report.Missing = append(report.Missing, item)
	}
	sort.Slice(report.Missing, func(i, j int) bool {
		a, b := report.Missing[i], report.Missing[j]
		if a.Dependent.String() != b.Dependent.String() {
			return a.Dependent.String() < b.Dependent.String()
		}
		if a.Dependency.String() != b.Dependency.String() {
			return a.Dependency.String() < b.Dependency.String()
		}
		return a.Reason < b.Reason
	})
	report.Ready = len(report.Missing) == 0
	return report
}

// ConfigFingerprint hashes the versioned resource payload and direct dependency
// declarations. It changes when the resource version or its dependency edges /
// pinned target versions change.
func ConfigFingerprint(resource Resource) string {
	hash := fnv.New64a()
	writeFingerprintField(hash, string(resource.Type))
	writeFingerprintField(hash, resource.Name)
	writeFingerprintField(hash, resource.Version)
	_, _ = hash.Write(resource.Content)
	for _, dependency := range resource.Dependencies {
		writeFingerprintField(hash, dependency.Ref.String())
		writeFingerprintField(hash, dependency.Version)
	}
	return strconv.FormatUint(hash.Sum64(), 16)
}

// ClosureFingerprint hashes the complete reachable configuration graph from a
// root. It lets a NACKed dependent observe a dependency resource version change
// without forcing unrelated, already-ACKed dependents to regenerate.
func ClosureFingerprint(root Ref, snapshot GraphSnapshot) string {
	report := snapshot.CheckIntegrity([]Ref{root})
	hash := fnv.New64a()
	for _, ref := range report.Closure {
		resource := snapshot.Resources[ref]
		writeFingerprintField(hash, ref.String())
		writeFingerprintField(hash, resource.Version)
		writeFingerprintField(hash, ConfigFingerprint(resource))
	}
	return strconv.FormatUint(hash.Sum64(), 16)
}

func writeFingerprintField(hash interface{ Write([]byte) (int, error) }, value string) {
	_, _ = hash.Write([]byte(value))
	_, _ = hash.Write([]byte{0})
}

func sortRefs(refs []Ref) {
	sort.Slice(refs, func(i, j int) bool { return refs[i].String() < refs[j].String() })
}
