package scheduler

import (
	"errors"
	"fmt"
	"sort"
)

// Snapshot is an immutable view of nodes, bound pods, disruption budgets and
// namespace labels. Its maps are private so callers cannot mutate an existing
// scheduling decision.
type Snapshot struct {
	nodes           map[string]*Node
	nodeNames       []string
	pods            map[string]*Pod
	podsByNode      map[string][]string
	pdbs            []PodDisruptionBudget
	namespaceLabels map[string]Labels
}

type snapshotConfig struct {
	pdbs            []PodDisruptionBudget
	namespaceLabels map[string]Labels
}

// SnapshotOption configures auxiliary snapshot metadata.
type SnapshotOption func(*snapshotConfig)

// WithPodDisruptionBudgets attaches disruption budgets to a snapshot.
func WithPodDisruptionBudgets(pdbs []PodDisruptionBudget) SnapshotOption {
	return func(config *snapshotConfig) {
		config.pdbs = append([]PodDisruptionBudget(nil), pdbs...)
	}
}

// WithPDBs is a short alias for WithPodDisruptionBudgets.
func WithPDBs(pdbs []PodDisruptionBudget) SnapshotOption {
	return WithPodDisruptionBudgets(pdbs)
}

// WithNamespaceLabels supplies labels used by namespace selectors.
func WithNamespaceLabels(labels map[string]Labels) SnapshotOption {
	return func(config *snapshotConfig) {
		config.namespaceLabels = make(map[string]Labels, len(labels))
		for namespace, values := range labels {
			config.namespaceLabels[namespace] = values.Clone()
		}
	}
}

// NewSnapshot builds a validated immutable snapshot. For convenience it
// accepts either []Node/[]*Node and []Pod/[]*Pod; nil is accepted for either
// argument. Duplicate node names or pod keys are rejected by keeping the first
// occurrence in deterministic input order.
func NewSnapshot(nodes interface{}, pods interface{}, opts ...SnapshotOption) *Snapshot {
	config := snapshotConfig{}
	for _, option := range opts {
		if option != nil {
			option(&config)
		}
	}

	nodeCopies := copyNodes(nodes)
	podCopies := copyPods(pods)
	return buildSnapshot(nodeCopies, podCopies, config)
}

// NewClusterSnapshot is a descriptive alias for NewSnapshot.
func NewClusterSnapshot(nodes interface{}, pods interface{}, opts ...SnapshotOption) *Snapshot {
	return NewSnapshot(nodes, pods, opts...)
}

// BuildSnapshot is an explicitly typed alternative to NewSnapshot.
func BuildSnapshot(nodes []*Node, pods []*Pod, opts ...SnapshotOption) *Snapshot {
	return NewSnapshot(nodes, pods, opts...)
}

func copyNodes(src interface{}) []*Node {
	switch value := src.(type) {
	case nil:
		return nil
	case []Node:
		out := make([]*Node, 0, len(value))
		for i := range value {
			out = append(out, value[i].Clone())
		}
		return out
	case []*Node:
		out := make([]*Node, 0, len(value))
		for _, node := range value {
			if node != nil {
				out = append(out, node.Clone())
			}
		}
		return out
	default:
		return nil
	}
}

func copyPods(src interface{}) []*Pod {
	switch value := src.(type) {
	case nil:
		return nil
	case []Pod:
		out := make([]*Pod, 0, len(value))
		for i := range value {
			out = append(out, value[i].Clone())
		}
		return out
	case []*Pod:
		out := make([]*Pod, 0, len(value))
		for _, pod := range value {
			if pod != nil {
				out = append(out, pod.Clone())
			}
		}
		return out
	default:
		return nil
	}
}

func buildSnapshot(nodes []*Node, pods []*Pod, config snapshotConfig) *Snapshot {
	snapshot := &Snapshot{
		nodes:           make(map[string]*Node, len(nodes)),
		pods:            make(map[string]*Pod, len(pods)),
		podsByNode:      make(map[string][]string),
		pdbs:            make([]PodDisruptionBudget, 0, len(config.pdbs)),
		namespaceLabels: make(map[string]Labels, len(config.namespaceLabels)),
	}

	for _, node := range nodes {
		if node == nil || node.Name == "" {
			continue
		}
		if _, exists := snapshot.nodes[node.Name]; exists {
			continue
		}
		snapshot.nodes[node.Name] = node
		snapshot.nodeNames = append(snapshot.nodeNames, node.Name)
	}
	sort.Strings(snapshot.nodeNames)

	for _, pod := range pods {
		if pod == nil {
			continue
		}
		key := pod.Key()
		if key == "" {
			continue
		}
		if _, exists := snapshot.pods[key]; exists {
			continue
		}
		cloned := pod.Clone()
		snapshot.pods[key] = cloned
		if cloned.NodeName != "" {
			snapshot.podsByNode[cloned.NodeName] = append(snapshot.podsByNode[cloned.NodeName], key)
		}
	}
	for nodeName := range snapshot.podsByNode {
		sort.Strings(snapshot.podsByNode[nodeName])
	}

	for _, budget := range config.pdbs {
		snapshot.pdbs = append(snapshot.pdbs, budget.Clone())
	}
	sort.Slice(snapshot.pdbs, func(i, j int) bool {
		if snapshot.pdbs[i].Namespace != snapshot.pdbs[j].Namespace {
			return snapshot.pdbs[i].Namespace < snapshot.pdbs[j].Namespace
		}
		return snapshot.pdbs[i].Name < snapshot.pdbs[j].Name
	})
	for namespace, labels := range config.namespaceLabels {
		snapshot.namespaceLabels[namespace] = labels.Clone()
	}
	return snapshot
}

// Nodes returns a deterministic copy of all nodes.
func (s *Snapshot) Nodes() []*Node {
	if s == nil {
		return nil
	}
	out := make([]*Node, 0, len(s.nodeNames))
	for _, name := range s.nodeNames {
		out = append(out, s.nodes[name].Clone())
	}
	return out
}

// NodeNames returns node names in lexical order.
func (s *Snapshot) NodeNames() []string {
	if s == nil {
		return nil
	}
	return append([]string(nil), s.nodeNames...)
}

// Node returns a copy of the named node.
func (s *Snapshot) Node(name string) (*Node, bool) {
	if s == nil {
		return nil, false
	}
	node, ok := s.nodes[name]
	if !ok {
		return nil, false
	}
	return node.Clone(), true
}

// Pod returns a copy of the pod with the given key.
func (s *Snapshot) Pod(key string) (*Pod, bool) {
	if s == nil {
		return nil, false
	}
	pod, ok := s.pods[key]
	if !ok {
		return nil, false
	}
	return pod.Clone(), true
}

// Pods returns all pods in deterministic key order.
func (s *Snapshot) Pods() []*Pod {
	if s == nil {
		return nil
	}
	keys := make([]string, 0, len(s.pods))
	for key := range s.pods {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	out := make([]*Pod, 0, len(keys))
	for _, key := range keys {
		out = append(out, s.pods[key].Clone())
	}
	return out
}

// PodsOnNode returns a deterministic copy of pods bound to node.
func (s *Snapshot) PodsOnNode(node string) []*Pod {
	if s == nil {
		return nil
	}
	keys := s.podsByNode[node]
	out := make([]*Pod, 0, len(keys))
	for _, key := range keys {
		if pod, ok := s.pods[key]; ok {
			out = append(out, pod.Clone())
		}
	}
	return out
}

// PDBs returns a copy of the snapshot's disruption budgets.
func (s *Snapshot) PDBs() []PodDisruptionBudget {
	if s == nil {
		return nil
	}
	out := make([]PodDisruptionBudget, len(s.pdbs))
	for i, budget := range s.pdbs {
		out[i] = budget.Clone()
	}
	return out
}

// WithPDBs returns a new snapshot sharing all immutable node and pod data but
// carrying the supplied budgets.
func (s *Snapshot) WithPDBs(pdbs []PodDisruptionBudget) *Snapshot {
	if s == nil {
		return NewSnapshot(nil, nil, WithPDBs(pdbs))
	}
	copied := make([]PodDisruptionBudget, len(pdbs))
	for i, budget := range pdbs {
		copied[i] = budget.Clone()
	}
	sort.Slice(copied, func(i, j int) bool {
		if copied[i].Namespace != copied[j].Namespace {
			return copied[i].Namespace < copied[j].Namespace
		}
		return copied[i].Name < copied[j].Name
	})
	return &Snapshot{
		nodes:           s.nodes,
		nodeNames:       s.nodeNames,
		pods:            s.pods,
		podsByNode:      s.podsByNode,
		pdbs:            copied,
		namespaceLabels: s.namespaceLabels,
	}
}

// NamespaceLabels returns a copy of labels for namespace.
func (s *Snapshot) NamespaceLabels(namespace string) Labels {
	if s == nil {
		return nil
	}
	return s.namespaceLabels[namespace].Clone()
}

// Txn starts a copy-on-write transaction against the snapshot.
func (s *Snapshot) Txn() *Txn {
	return &Txn{
		base:    s,
		evicted: make(map[string]*Pod),
		added:   make(map[string]*Pod),
	}
}

// Begin is an alias for Txn.
func (s *Snapshot) Begin() *Txn {
	return s.Txn()
}

// Bind returns a new snapshot with pod bound to pod.NodeName.
func (s *Snapshot) Bind(pod *Pod) (*Snapshot, error) {
	if s == nil {
		return nil, errors.New("scheduler: nil snapshot")
	}
	txn := s.Txn()
	if err := txn.Bind(pod); err != nil {
		return nil, err
	}
	return txn.Commit(), nil
}

// Evict returns a new snapshot with the pod identified by key removed.
func (s *Snapshot) Evict(key string) (*Snapshot, error) {
	if s == nil {
		return nil, errors.New("scheduler: nil snapshot")
	}
	txn := s.Txn()
	if err := txn.Evict(key); err != nil {
		return nil, err
	}
	return txn.Commit(), nil
}

// Txn is a copy-on-write overlay. Reads fall through to the immutable base;
// writes allocate only the changed entries. Rollback discards every overlay
// entry without touching the base snapshot.
type Txn struct {
	base    *Snapshot
	evicted map[string]*Pod
	added   map[string]*Pod
}

// Bind adds or relocates pod in the transaction. NodeName must name an existing
// node.
func (t *Txn) Bind(pod *Pod) error {
	if t == nil || t.base == nil {
		return errors.New("scheduler: nil transaction")
	}
	if pod == nil || pod.Key() == "" {
		return errors.New("scheduler: pod must have a non-empty UID or name")
	}
	if pod.NodeName == "" {
		return errors.New("scheduler: bound pod must have a node name")
	}
	if _, exists := t.base.nodes[pod.NodeName]; !exists {
		return fmt.Errorf("scheduler: node %q does not exist", pod.NodeName)
	}
	cloned := pod.Clone()
	key := cloned.Key()
	if existing, ok := t.viewPod(key); ok && existing.NodeName != "" && existing.NodeName != cloned.NodeName {
		return fmt.Errorf("scheduler: pod %q is already bound to node %q", key, existing.NodeName)
	}
	delete(t.evicted, key)
	t.added[key] = cloned
	return nil
}

// Evict removes the pod with the given key from the transaction.
func (t *Txn) Evict(key string) error {
	if t == nil || t.base == nil {
		return errors.New("scheduler: nil transaction")
	}
	if _, ok := t.viewPod(key); !ok {
		return fmt.Errorf("scheduler: pod %q does not exist", key)
	}
	delete(t.added, key)
	if pod, ok := t.base.pods[key]; ok {
		t.evicted[key] = pod
	}
	return nil
}

// EvictPod evicts pod by identity.
func (t *Txn) EvictPod(pod *Pod) error {
	if pod == nil {
		return errors.New("scheduler: nil pod")
	}
	return t.Evict(pod.Key())
}

// Rollback discards every change since the transaction was created or last
// committed.
func (t *Txn) Rollback() {
	if t == nil {
		return
	}
	t.evicted = make(map[string]*Pod)
	t.added = make(map[string]*Pod)
}

// Commit materializes the overlay as a new immutable snapshot. Existing
// snapshot data is shared; only affected pod/node slices are copied.
func (t *Txn) Commit() *Snapshot {
	if t == nil || t.base == nil {
		return nil
	}

	pods := make(map[string]*Pod, len(t.base.pods)+len(t.added))
	for key, pod := range t.base.pods {
		if _, removed := t.evicted[key]; !removed {
			pods[key] = pod
		}
	}
	affected := make(map[string]bool)
	for key := range t.evicted {
		if pod, ok := t.base.pods[key]; ok && pod.NodeName != "" {
			affected[pod.NodeName] = true
		}
	}
	for key, pod := range t.added {
		pods[key] = pod
		if pod.NodeName != "" {
			affected[pod.NodeName] = true
		}
	}

	podsByNode := make(map[string][]string, len(t.base.podsByNode))
	for nodeName, keys := range t.base.podsByNode {
		if !affected[nodeName] {
			podsByNode[nodeName] = keys
		}
	}
	for nodeName := range affected {
		keys := make([]string, 0)
		for _, key := range t.base.podsByNode[nodeName] {
			pod, ok := pods[key]
			if ok && pod.NodeName == nodeName {
				keys = append(keys, key)
			}
		}
		for key, pod := range t.added {
			if pod.NodeName != nodeName {
				continue
			}
			found := false
			for _, existing := range keys {
				if existing == key {
					found = true
					break
				}
			}
			if !found {
				keys = append(keys, key)
			}
		}
		sort.Strings(keys)
		podsByNode[nodeName] = keys
	}

	next := &Snapshot{
		nodes:           t.base.nodes,
		nodeNames:       t.base.nodeNames,
		pods:            pods,
		podsByNode:      podsByNode,
		pdbs:            t.base.pdbs,
		namespaceLabels: t.base.namespaceLabels,
	}
	t.Rollback()
	return next
}

// EvictedPods returns copies of pods evicted in the current overlay.
func (t *Txn) EvictedPods() []*Pod {
	if t == nil {
		return nil
	}
	keys := make([]string, 0, len(t.evicted))
	for key := range t.evicted {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	out := make([]*Pod, 0, len(keys))
	for _, key := range keys {
		out = append(out, t.evicted[key].Clone())
	}
	return out
}

// AddedPods returns copies of pods added in the current overlay.
func (t *Txn) AddedPods() []*Pod {
	if t == nil {
		return nil
	}
	keys := make([]string, 0, len(t.added))
	for key := range t.added {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	out := make([]*Pod, 0, len(keys))
	for _, key := range keys {
		out = append(out, t.added[key].Clone())
	}
	return out
}

// Snapshot materializes the current transaction state without consuming it.
func (t *Txn) Snapshot() *Snapshot {
	if t == nil || t.base == nil {
		return nil
	}
	clone := &Txn{
		base:    t.base,
		evicted: make(map[string]*Pod, len(t.evicted)),
		added:   make(map[string]*Pod, len(t.added)),
	}
	for key, pod := range t.evicted {
		clone.evicted[key] = pod
	}
	for key, pod := range t.added {
		clone.added[key] = pod
	}
	return clone.Commit()
}

// stateView is the read-only interface shared by snapshots and transactions.
// It is deliberately private to prevent external mutation through the view.
type stateView interface {
	viewNode(name string) (*Node, bool)
	viewNodeNames() []string
	viewPod(key string) (*Pod, bool)
	viewPodsOnNode(name string) []*Pod
	viewAllPods() []*Pod
	viewNamespaceLabels(namespace string) Labels
	viewPDBs() []PodDisruptionBudget
}

func (s *Snapshot) viewNode(name string) (*Node, bool) {
	if s == nil {
		return nil, false
	}
	node, ok := s.nodes[name]
	return node, ok
}

func (s *Snapshot) viewNodeNames() []string {
	if s == nil {
		return nil
	}
	return s.nodeNames
}

func (s *Snapshot) viewPod(key string) (*Pod, bool) {
	if s == nil {
		return nil, false
	}
	pod, ok := s.pods[key]
	return pod, ok
}

func (s *Snapshot) viewPodsOnNode(name string) []*Pod {
	if s == nil {
		return nil
	}
	keys := s.podsByNode[name]
	out := make([]*Pod, 0, len(keys))
	for _, key := range keys {
		if pod, ok := s.pods[key]; ok {
			out = append(out, pod)
		}
	}
	return out
}

func (s *Snapshot) viewAllPods() []*Pod {
	if s == nil {
		return nil
	}
	keys := make([]string, 0, len(s.pods))
	for key := range s.pods {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	out := make([]*Pod, 0, len(keys))
	for _, key := range keys {
		out = append(out, s.pods[key])
	}
	return out
}

func (s *Snapshot) viewNamespaceLabels(namespace string) Labels {
	if s == nil {
		return nil
	}
	return s.namespaceLabels[namespace]
}

func (s *Snapshot) viewPDBs() []PodDisruptionBudget {
	if s == nil {
		return nil
	}
	return s.pdbs
}

func (t *Txn) viewNode(name string) (*Node, bool) {
	if t == nil || t.base == nil {
		return nil, false
	}
	return t.base.viewNode(name)
}

func (t *Txn) viewNodeNames() []string {
	if t == nil || t.base == nil {
		return nil
	}
	return t.base.nodeNames
}

func (t *Txn) viewPod(key string) (*Pod, bool) {
	if t == nil || t.base == nil {
		return nil, false
	}
	if pod, ok := t.added[key]; ok {
		return pod, true
	}
	if _, removed := t.evicted[key]; removed {
		return nil, false
	}
	return t.base.viewPod(key)
}

func (t *Txn) viewPodsOnNode(name string) []*Pod {
	if t == nil || t.base == nil {
		return nil
	}
	out := make([]*Pod, 0)
	for _, key := range t.base.podsByNode[name] {
		if pod, ok := t.viewPod(key); ok && pod.NodeName == name {
			out = append(out, pod)
		}
	}
	for key, pod := range t.added {
		if pod.NodeName != name {
			continue
		}
		found := false
		for _, existing := range t.base.podsByNode[name] {
			if existing == key {
				found = true
				break
			}
		}
		if !found {
			out = append(out, pod)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Key() < out[j].Key() })
	return out
}

func (t *Txn) viewAllPods() []*Pod {
	if t == nil || t.base == nil {
		return nil
	}
	keys := make(map[string]struct{}, len(t.base.pods)+len(t.added))
	for key := range t.base.pods {
		keys[key] = struct{}{}
	}
	for key := range t.added {
		keys[key] = struct{}{}
	}
	ordered := make([]string, 0, len(keys))
	for key := range keys {
		if _, removed := t.evicted[key]; removed {
			continue
		}
		ordered = append(ordered, key)
	}
	sort.Strings(ordered)
	out := make([]*Pod, 0, len(ordered))
	for _, key := range ordered {
		if pod, ok := t.viewPod(key); ok {
			out = append(out, pod)
		}
	}
	return out
}

func (t *Txn) viewNamespaceLabels(namespace string) Labels {
	if t == nil || t.base == nil {
		return nil
	}
	return t.base.namespaceLabels[namespace]
}

func (t *Txn) viewPDBs() []PodDisruptionBudget {
	if t == nil || t.base == nil {
		return nil
	}
	return t.base.pdbs
}
