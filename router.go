package igmpv3

import (
	"sort"
	"sync"
	"time"
)

type sourceRecord struct {
	// expiry is zero for the Y set of an EXCLUDE state.
	expiry time.Time
}

type groupEntry struct {
	group       Group
	mode        FilterMode
	groupExpiry time.Time
	sources     map[Source]sourceRecord

	// Older-version host presence is kept per group, matching RFC 3376
	// section 7.3.2.
	v1HostExpiry time.Time
	v2HostExpiry time.Time
}

func (g *groupEntry) hostCompat(now time.Time) CompatibilityMode {
	v1 := g.v1HostExpiry.After(now)
	v2 := g.v2HostExpiry.After(now)
	switch {
	case v1:
		return CompatIGMPv1
	case v2:
		return CompatIGMPv2
	default:
		return CompatIGMPv3
	}
}

func (g *groupEntry) hostCompatUntil() time.Time {
	if g.v1HostExpiry.After(g.v2HostExpiry) {
		return g.v1HostExpiry
	}
	return g.v2HostExpiry
}

type eventKind uint8

const (
	eventSourceQuery eventKind = iota
	eventGroupQuery
	eventGeneralQuery
)

type queryEvent struct {
	at         time.Time
	kind       eventKind
	group      Group
	sources    []Source
	generation uint64
	retrans    int
}

// Router is an IGMPv3 router state machine for one interface.
type Router struct {
	mu  sync.Mutex
	cfg Config
	now time.Time

	groups map[Group]*groupEntry
	events []queryEvent

	sourceQueryGeneration map[Group]uint64
	groupQueryGeneration  map[Group]uint64

	// Queriers on the link whose address is lower than RouterAddress.
	otherQueriers  map[Source]time.Time
	olderV1Querier time.Time
	olderV2Querier time.Time
	wasQuerier     bool
	started        bool
}

// NewRouter creates a router with a virtual clock starting at the Unix epoch.
func NewRouter(cfg Config) *Router {
	r := &Router{
		cfg:                   cfg.normalized(),
		now:                   time.Unix(0, 0).UTC(),
		groups:                make(map[Group]*groupEntry),
		sourceQueryGeneration: make(map[Group]uint64),
		groupQueryGeneration:  make(map[Group]uint64),
		otherQueriers:         make(map[Source]time.Time),
		wasQuerier:            true,
	}
	return r
}

// New is an alias for NewRouter.
func New(cfg Config) *Router { return NewRouter(cfg) }

// NewRouterAt is NewRouter with an explicit initial virtual time.
func NewRouterAt(cfg Config, now time.Time) *Router {
	r := NewRouter(cfg)
	r.now = now
	return r
}

// Config returns the normalized configuration.
func (r *Router) Config() Config {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.cfg
}

// Now returns the router's virtual clock.
func (r *Router) Now() time.Time {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.now
}

// Start emits the initial startup general-query burst if this router is the
// querier. It is idempotent.
func (r *Router) Start() []Query {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.started {
		return nil
	}
	r.started = true
	if !r.isQuerierLocked() {
		return nil
	}
	return r.generalBurstLocked()
}

// SendGeneralQuery emits one general query if this router is the querier.
// State-change queries are emitted automatically; callers may use this method
// for their periodic Query Interval timer.
func (r *Router) SendGeneralQuery() []Query {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.isQuerierLocked() {
		return nil
	}
	return []Query{r.generalQueryLocked()}
}

// ProcessRecord applies one IGMPv3 group record at the current virtual time.
// It returns the queries that must be transmitted immediately. Query
// retransmissions are returned later by Advance.
func (r *Router) ProcessRecord(group Group, record GroupRecord) []Query {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.processRecordLocked(group, record)
}

// ProcessRecordType is a convenience form of ProcessRecord.
func (r *Router) ProcessRecordType(group Group, typ RecordType, sources ...Source) []Query {
	return r.ProcessRecord(group, GroupRecord{Type: typ, Sources: sources})
}

// ReceiveRecord is an alias for ProcessRecord.
func (r *Router) ReceiveRecord(group Group, record GroupRecord) []Query {
	return r.ProcessRecord(group, record)
}

// ReceiveReport accepts a membership report. Versions 1 and 2 enter
// older-version host compatibility mode; version 3 applies Record.
func (r *Router) ReceiveReport(report Report) []Query {
	r.mu.Lock()
	defer r.mu.Unlock()
	switch report.Version {
	case 0, IGMPv3:
		return r.processRecordLocked(report.Group, report.Record)
	case IGMPv1, IGMPv2:
		r.legacyReportLocked(report.Group, report.Version)
		return nil
	default:
		return nil
	}
}

// ProcessReport is an alias for ReceiveReport.
func (r *Router) ProcessReport(report Report) []Query {
	return r.ReceiveReport(report)
}

// HandleReport is an alias for ReceiveReport.
func (r *Router) HandleReport(report Report) []Query {
	return r.ReceiveReport(report)
}

// ApplyRecord is an alias for ProcessRecord.
func (r *Router) ApplyRecord(group Group, record GroupRecord) []Query {
	return r.ProcessRecord(group, record)
}

// ProcessV1Report records the presence of an IGMPv1 host for group.
func (r *Router) ProcessV1Report(group Group) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.legacyReportLocked(group, IGMPv1)
}

// ProcessV2Report records the presence of an IGMPv2 host for group.
func (r *Router) ProcessV2Report(group Group) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.legacyReportLocked(group, IGMPv2)
}

// ProcessOlderVersionReport records a version 1 or 2 host report.
func (r *Router) ProcessOlderVersionReport(group Group, version uint8) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.legacyReportLocked(group, version)
}

func (r *Router) legacyReportLocked(group Group, version uint8) {
	if !group.IsValid() || (version != IGMPv1 && version != IGMPv2) {
		return
	}
	g := r.ensureGroupLocked(group)
	// A v1/v2 Join is equivalent to an EXCLUDE {} membership. Source
	// filters are ignored until the older-host timer expires.
	g.mode = FilterModeExclude
	g.sources = make(map[Source]sourceRecord)
	g.groupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
	if version == IGMPv1 {
		g.v1HostExpiry = r.now.Add(r.cfg.OlderVersionHostPresentTimeout)
	} else {
		g.v2HostExpiry = r.now.Add(r.cfg.OlderVersionHostPresentTimeout)
	}
	if until := g.hostCompatUntil(); until.After(g.groupExpiry) {
		g.groupExpiry = until
	}
}

func (r *Router) ensureGroupLocked(group Group) *groupEntry {
	g := r.groups[group]
	if g == nil {
		g = &groupEntry{
			group:   group,
			mode:    FilterModeInclude,
			sources: make(map[Source]sourceRecord),
		}
		r.groups[group] = g
	}
	return g
}

func (r *Router) deleteGroupLocked(group Group) {
	delete(r.groups, group)
}

func (r *Router) processRecordLocked(group Group, record GroupRecord) []Query {
	if !group.IsValid() || record.Type < RecordModeIsInclude || record.Type > RecordBlockOldSources {
		return nil
	}
	if g := r.groups[group]; g != nil && g.hostCompat(r.now) != CompatIGMPv3 {
		// RFC 3376 section 7.3.2: ignore v3 reports while an older-version
		// host is present for this group.
		return nil
	}

	g := r.groups[group]
	if g == nil {
		g = &groupEntry{
			group:   group,
			mode:    FilterModeInclude,
			sources: make(map[Source]sourceRecord),
		}
		r.groups[group] = g
	}

	sources := uniqueSources(record.Sources)
	set := sourceSet(sources)
	var out []Query

	switch g.mode {
	case FilterModeInclude:
		out = r.processIncludeLocked(g, record.Type, sources, set)
	case FilterModeExclude:
		out = r.processExcludeLocked(g, record.Type, sources, set)
	default:
		return nil
	}

	if g.mode == FilterModeInclude {
		g.groupExpiry = time.Time{}
		r.pruneZeroSourcesLocked(g)
		if r.activeSourcesLocked(g) == 0 {
			r.deleteGroupLocked(group)
		}
	} else {
		if g.groupExpiry.IsZero() {
			g.groupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
		}
	}

	return out
}

func (r *Router) processIncludeLocked(g *groupEntry, typ RecordType, list []Source, set map[Source]struct{}) []Query {
	switch typ {
	case RecordModeIsInclude:
		for _, src := range list {
			g.sources[src] = sourceRecord{expiry: r.now.Add(r.cfg.GroupMembershipInterval)}
		}
	case RecordModeIsExclude:
		old := cloneSources(g.sources)
		next := make(map[Source]sourceRecord)
		for src, rec := range old {
			if _, ok := set[src]; ok {
				next[src] = rec
			}
		}
		for src := range set {
			if _, ok := old[src]; !ok {
				next[src] = sourceRecord{}
			}
		}
		g.sources = next
		g.mode = FilterModeExclude
		g.groupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
	case RecordChangeToIncludeMode:
		oldActive := r.activeSourceSetLocked(g)
		for _, src := range list {
			g.sources[src] = sourceRecord{expiry: r.now.Add(r.cfg.GroupMembershipInterval)}
		}
		querySources := differenceSet(oldActive, set)
		return r.sendGroupAndSourceQueryLocked(g, querySources)
	case RecordChangeToExcludeMode:
		oldActive := r.activeSourceSetLocked(g)
		old := cloneSources(g.sources)
		next := make(map[Source]sourceRecord)
		for src, rec := range old {
			if _, ok := set[src]; ok {
				next[src] = rec
			}
		}
		for src := range set {
			if _, ok := old[src]; !ok {
				next[src] = sourceRecord{}
			}
		}
		g.sources = next
		g.mode = FilterModeExclude
		g.groupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
		querySources := intersectionSet(oldActive, set)
		return r.sendGroupAndSourceQueryLocked(g, querySources)
	case RecordAllowNewSources:
		for _, src := range list {
			g.sources[src] = sourceRecord{expiry: r.now.Add(r.cfg.GroupMembershipInterval)}
		}
	case RecordBlockOldSources:
		active := r.activeSourceSetLocked(g)
		return r.sendGroupAndSourceQueryLocked(g, intersectionSet(active, set))
	}
	return nil
}

func (r *Router) processExcludeLocked(g *groupEntry, typ RecordType, list []Source, set map[Source]struct{}) []Query {
	switch typ {
	case RecordModeIsInclude, RecordAllowNewSources:
		for _, src := range list {
			g.sources[src] = sourceRecord{expiry: r.now.Add(r.cfg.GroupMembershipInterval)}
		}
	case RecordModeIsExclude:
		old := cloneSources(g.sources)
		next := make(map[Source]sourceRecord)
		for src, rec := range old {
			if _, ok := set[src]; ok {
				next[src] = rec
			}
		}
		for src := range set {
			if _, ok := old[src]; !ok {
				next[src] = sourceRecord{expiry: r.now.Add(r.cfg.GroupMembershipInterval)}
			}
		}
		g.sources = next
		g.groupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
	case RecordChangeToIncludeMode:
		oldActive := r.activeSourceSetLocked(g)
		for _, src := range list {
			g.sources[src] = sourceRecord{expiry: r.now.Add(r.cfg.GroupMembershipInterval)}
		}
		querySources := differenceSet(oldActive, set)
		out := r.sendGroupAndSourceQueryLocked(g, querySources)
		out = append(out, r.sendGroupQueryLocked(g)...)
		return out
	case RecordChangeToExcludeMode:
		old := cloneSources(g.sources)
		oldGroupExpiry := g.groupExpiry
		if oldGroupExpiry.IsZero() || !oldGroupExpiry.After(r.now) {
			oldGroupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
		}
		next := make(map[Source]sourceRecord)
		for src, rec := range old {
			if _, ok := set[src]; ok {
				next[src] = rec
			}
		}
		for src := range set {
			if _, ok := old[src]; !ok {
				next[src] = sourceRecord{expiry: oldGroupExpiry}
			}
		}
		g.sources = next
		g.groupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
		querySources := make(map[Source]struct{})
		for src := range set {
			if rec, ok := old[src]; !ok || !rec.expiry.IsZero() {
				querySources[src] = struct{}{}
			}
		}
		return r.sendGroupAndSourceQueryLocked(g, sortedSourceMap(querySources))
	case RecordBlockOldSources:
		groupExpiry := g.groupExpiry
		if groupExpiry.IsZero() || !groupExpiry.After(r.now) {
			groupExpiry = r.now.Add(r.cfg.GroupMembershipInterval)
		}
		querySet := make(map[Source]struct{})
		for src := range set {
			rec, ok := g.sources[src]
			if !ok {
				g.sources[src] = sourceRecord{expiry: groupExpiry}
				querySet[src] = struct{}{}
				continue
			}
			if rec.expiry.IsZero() {
				// Already in Y; no query for an already excluded source.
				continue
			}
			querySet[src] = struct{}{}
		}
		return r.sendGroupAndSourceQueryLocked(g, sortedSourceMap(querySet))
	}
	return nil
}

func cloneSources(in map[Source]sourceRecord) map[Source]sourceRecord {
	out := make(map[Source]sourceRecord, len(in))
	for src, rec := range in {
		out[src] = rec
	}
	return out
}

func (r *Router) activeSourceSetLocked(g *groupEntry) map[Source]struct{} {
	out := make(map[Source]struct{})
	for src, rec := range g.sources {
		if rec.expiry.After(r.now) {
			out[src] = struct{}{}
		}
	}
	return out
}

func (r *Router) activeSourcesLocked(g *groupEntry) int {
	n := 0
	for _, rec := range g.sources {
		if rec.expiry.After(r.now) {
			n++
		}
	}
	return n
}

func (r *Router) pruneZeroSourcesLocked(g *groupEntry) {
	for src, rec := range g.sources {
		if rec.expiry.IsZero() {
			delete(g.sources, src)
		}
	}
}

func differenceSet(a, b map[Source]struct{}) []Source {
	out := make([]Source, 0)
	for src := range a {
		if _, ok := b[src]; !ok {
			out = append(out, src)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Compare(out[j]) < 0 })
	return out
}

func intersectionSet(a, b map[Source]struct{}) []Source {
	out := make([]Source, 0)
	for src := range a {
		if _, ok := b[src]; ok {
			out = append(out, src)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Compare(out[j]) < 0 })
	return out
}

// sendGroupAndSourceQueryLocked implements the Send Q(G,A) action. Sources
// with timers above LMQT are lowered to LMQT, as required by RFC 3376
// section 6.4.2, and a retransmission burst is scheduled.
func (r *Router) sendGroupAndSourceQueryLocked(g *groupEntry, requested []Source) []Query {
	if !r.isQuerierLocked() || g == nil || len(requested) == 0 {
		return nil
	}
	lmqt := r.now.Add(r.cfg.LastMemberQueryTime)
	active := make([]Source, 0, len(requested))
	for _, src := range requested {
		rec, ok := g.sources[src]
		if !ok || !rec.expiry.After(r.now) {
			continue
		}
		if rec.expiry.After(lmqt) {
			g.sources[src] = sourceRecord{expiry: lmqt}
		}
		active = append(active, src)
	}
	active = uniqueSources(active)
	if len(active) == 0 {
		return nil
	}
	version := r.queryVersionLocked()
	if version < IGMPv3 {
		// IGMPv1/v2 have no Group-and-Source-Specific Query. Retain the
		// local source-timer reduction above, but send a group query that
		// older hosts and routers can parse.
		if g.groupExpiry.After(lmqt) {
			g.groupExpiry = lmqt
		}
		return r.groupQueryBurstLocked(g, version)
	}
	gen := r.nextSourceGenerationLocked(g.group)
	immediate := Query{
		Kind:            QueryGroupAndSourceSpecific,
		Version:         version,
		Querier:         r.cfg.RouterAddress,
		Group:           g.group,
		Sources:         append([]Source(nil), active...),
		Suppress:        false,
		MaxResponseCode: r.maxResponseCodeLocked(version),
		MaxResponseTime: r.cfg.QueryResponseInterval,
		Time:            r.now,
		Retransmission:  0,
	}
	out := []Query{immediate}
	for i := 1; i < r.cfg.LastMemberQueryCount; i++ {
		at := r.now.Add(time.Duration(i) * r.cfg.LastMemberQueryInterval)
		r.events = append(r.events, queryEvent{
			at:         at,
			kind:       eventSourceQuery,
			group:      g.group,
			sources:    append([]Source(nil), active...),
			generation: gen,
			retrans:    i,
		})
	}
	return out
}

func (r *Router) nextSourceGenerationLocked(group Group) uint64 {
	r.sourceQueryGeneration[group]++
	return r.sourceQueryGeneration[group]
}

func (r *Router) sendGroupQueryLocked(g *groupEntry) []Query {
	if !r.isQuerierLocked() || g == nil || g.mode != FilterModeExclude {
		return nil
	}
	lmqt := r.now.Add(r.cfg.LastMemberQueryTime)
	if g.groupExpiry.After(lmqt) {
		g.groupExpiry = lmqt
	}
	return r.groupQueryBurstLocked(g, r.queryVersionLocked())
}

func (r *Router) groupQueryBurstLocked(g *groupEntry, version uint8) []Query {
	group := g.group
	gen := r.nextGroupGenerationLocked(group)
	q := Query{
		Kind:            QueryGroupSpecific,
		Version:         version,
		Querier:         r.cfg.RouterAddress,
		Group:           group,
		Suppress:        false,
		MaxResponseCode: r.maxResponseCodeLocked(version),
		MaxResponseTime: r.cfg.QueryResponseInterval,
		Time:            r.now,
		Retransmission:  0,
	}
	out := []Query{q}
	for i := 1; i < r.cfg.LastMemberQueryCount; i++ {
		at := r.now.Add(time.Duration(i) * r.cfg.LastMemberQueryInterval)
		r.events = append(r.events, queryEvent{
			at:         at,
			kind:       eventGroupQuery,
			group:      group,
			generation: gen,
			retrans:    i,
		})
	}
	return out
}

func (r *Router) nextGroupGenerationLocked(group Group) uint64 {
	r.groupQueryGeneration[group]++
	return r.groupQueryGeneration[group]
}

// ReceiveQuery processes a query heard on the interface. It performs querier
// election/version tracking and, when S=0, lowers the corresponding group or
// source timers to LMQT.
func (r *Router) ReceiveQuery(q Query) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.receiveQueryLocked(q)
}

// ProcessQuery is an alias for ReceiveQuery.
func (r *Router) ProcessQuery(q Query) {
	r.ReceiveQuery(q)
}

// HandleQuery is an alias for ReceiveQuery.
func (r *Router) HandleQuery(q Query) {
	r.ReceiveQuery(q)
}

func (r *Router) receiveQueryLocked(q Query) {
	version := q.Version
	if version == 0 {
		version = IGMPv3
	}
	if q.Querier.IsValid() && q.Querier != r.cfg.RouterAddress {
		if version == IGMPv1 {
			r.olderV1Querier = r.now.Add(r.cfg.OlderVersionQuerierPresentTimeout)
		} else if version == IGMPv2 {
			r.olderV2Querier = r.now.Add(r.cfg.OlderVersionQuerierPresentTimeout)
		}
		r.noteQuerierLocked(q.Querier)
	}

	if q.Suppress {
		r.wasQuerier = r.isQuerierLocked()
		return
	}
	if !q.Group.IsValid() {
		r.wasQuerier = r.isQuerierLocked()
		return
	}
	g := r.groups[q.Group]
	if g == nil {
		r.wasQuerier = r.isQuerierLocked()
		return
	}
	lmqt := r.now.Add(r.cfg.LastMemberQueryTime)
	if len(q.Sources) == 0 {
		if g.mode == FilterModeExclude && g.groupExpiry.After(lmqt) {
			if until := g.hostCompatUntil(); until.After(lmqt) {
				lmqt = until
			}
			g.groupExpiry = lmqt
		}
	} else {
		for _, src := range uniqueSources(q.Sources) {
			rec, ok := g.sources[src]
			if !ok || !rec.expiry.After(lmqt) {
				continue
			}
			rec.expiry = lmqt
			g.sources[src] = rec
		}
	}
	r.wasQuerier = r.isQuerierLocked()
}

func (r *Router) noteQuerierLocked(sender Source) {
	if !sender.IsValid() {
		return
	}
	if r.cfg.RouterAddress.IsValid() {
		if sender.Compare(r.cfg.RouterAddress) >= 0 {
			return
		}
	}
	r.otherQueriers[sender] = r.now.Add(r.cfg.OtherQuerierPresentTimeout)
}

func (r *Router) isQuerierLocked() bool {
	for sender, until := range r.otherQueriers {
		if !until.After(r.now) {
			continue
		}
		if !r.cfg.RouterAddress.IsValid() || sender.Compare(r.cfg.RouterAddress) < 0 {
			return false
		}
	}
	return true
}

// IsQuerier reports whether this router is the elected querier.
func (r *Router) IsQuerier() bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.isQuerierLocked()
}

// Querier returns the elected querier address, or an invalid address if none.
func (r *Router) Querier() Source {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.isQuerierLocked() {
		return r.cfg.RouterAddress
	}
	var best Source
	for sender, until := range r.otherQueriers {
		if !until.After(r.now) {
			continue
		}
		if !best.IsValid() || sender.Compare(best) < 0 {
			best = sender
		}
	}
	return best
}

// OtherQuerierPresent returns the remaining other-querier timer and the
// lowest competing querier address.
func (r *Router) OtherQuerierPresent() (time.Duration, Source) {
	r.mu.Lock()
	defer r.mu.Unlock()
	var best Source
	var until time.Time
	for sender, expiry := range r.otherQueriers {
		if !expiry.After(r.now) {
			continue
		}
		if !best.IsValid() || sender.Compare(best) < 0 {
			best = sender
			until = expiry
		}
	}
	return remaining(until, r.now), best
}

// InterfaceCompatibility returns the oldest IGMP version of a querier heard on
// this interface.
func (r *Router) InterfaceCompatibility() CompatibilityMode {
	r.mu.Lock()
	defer r.mu.Unlock()
	switch {
	case r.olderV1Querier.After(r.now):
		return CompatIGMPv1
	case r.olderV2Querier.After(r.now):
		return CompatIGMPv2
	default:
		return CompatIGMPv3
	}
}

// GroupCompatibility returns the older-version host compatibility mode for a
// group.
func (r *Router) GroupCompatibility(group Group) CompatibilityMode {
	r.mu.Lock()
	defer r.mu.Unlock()
	g := r.groups[group]
	if g == nil {
		return CompatIGMPv3
	}
	return g.hostCompat(r.now)
}

// OlderVersionHostPresent returns the remaining older-host timer for group.
func (r *Router) OlderVersionHostPresent(group Group) time.Duration {
	r.mu.Lock()
	defer r.mu.Unlock()
	g := r.groups[group]
	if g == nil {
		return 0
	}
	return remaining(g.hostCompatUntil(), r.now)
}

// Advance moves the virtual clock and returns every query transmission due in
// the interval, including robust retransmissions and querier takeover events.
func (r *Router) Advance(d time.Duration) []Query {
	r.mu.Lock()
	defer r.mu.Unlock()
	if d < 0 {
		d = 0
	}
	return r.advanceToLocked(r.now.Add(d))
}

// AdvanceTo advances the virtual clock to an absolute time.
func (r *Router) AdvanceTo(t time.Time) []Query {
	r.mu.Lock()
	defer r.mu.Unlock()
	if t.Before(r.now) {
		t = r.now
	}
	return r.advanceToLocked(t)
}

func (r *Router) advanceToLocked(target time.Time) []Query {
	var out []Query
	for {
		next, ok := r.nextTimeLocked()
		if !ok || next.After(target) {
			break
		}
		if next.Before(r.now) {
			next = r.now
		}
		r.now = next

		// Queries scheduled for this instant are emitted before timers with
		// the same deadline expire.
		var due []int
		for i := range r.events {
			if !r.events[i].at.After(r.now) {
				due = append(due, i)
			}
		}
		sort.SliceStable(due, func(i, j int) bool {
			return r.events[due[i]].at.Before(r.events[due[j]].at)
		})
		for _, idx := range due {
			ev := r.events[idx]
			out = append(out, r.dispatchEventLocked(ev)...)
		}
		if len(due) > 0 {
			dueSet := make(map[int]struct{}, len(due))
			for _, idx := range due {
				dueSet[idx] = struct{}{}
			}
			kept := make([]queryEvent, 0, len(r.events)-len(due))
			for i, ev := range r.events {
				if _, drop := dueSet[i]; !drop {
					kept = append(kept, ev)
				}
			}
			r.events = kept
		}
		r.expireTimersLocked()
		if !r.wasQuerier && r.isQuerierLocked() {
			r.wasQuerier = true
			out = append(out, r.generalBurstLocked()...)
		} else {
			r.wasQuerier = r.isQuerierLocked()
		}
	}
	r.now = target
	if !r.wasQuerier && r.isQuerierLocked() {
		r.wasQuerier = true
		out = append(out, r.generalBurstLocked()...)
	}
	r.wasQuerier = r.isQuerierLocked()
	return out
}

func (r *Router) nextTimeLocked() (time.Time, bool) {
	var next time.Time
	consider := func(t time.Time) {
		if t.IsZero() || !t.After(r.now) {
			return
		}
		if next.IsZero() || t.Before(next) {
			next = t
		}
	}
	for _, ev := range r.events {
		consider(ev.at)
	}
	for _, g := range r.groups {
		if g.mode == FilterModeExclude {
			consider(g.groupExpiry)
		}
		for _, rec := range g.sources {
			if !rec.expiry.IsZero() {
				consider(rec.expiry)
			}
		}
		consider(g.v1HostExpiry)
		consider(g.v2HostExpiry)
	}
	for _, until := range r.otherQueriers {
		consider(until)
	}
	consider(r.olderV1Querier)
	consider(r.olderV2Querier)
	return next, !next.IsZero()
}

func (r *Router) dispatchEventLocked(ev queryEvent) []Query {
	if !r.isQuerierLocked() {
		return nil
	}
	version := r.queryVersionLocked()
	switch ev.kind {
	case eventSourceQuery:
		if ev.generation != r.sourceQueryGeneration[ev.group] {
			return nil
		}
		g := r.groups[ev.group]
		if g == nil {
			return nil
		}
		if version < IGMPv3 {
			return []Query{{
				Kind:            QueryGroupSpecific,
				Version:         version,
				Querier:         r.cfg.RouterAddress,
				Group:           ev.group,
				MaxResponseCode: r.maxResponseCodeLocked(version),
				MaxResponseTime: r.cfg.QueryResponseInterval,
				Time:            r.now,
				Retransmission:  ev.retrans,
			}}
		}
		lmqt := r.now.Add(r.cfg.LastMemberQueryTime)
		var high, low []Source
		for _, src := range ev.sources {
			rec, ok := g.sources[src]
			if !ok || !rec.expiry.After(r.now) {
				continue
			}
			if rec.expiry.After(lmqt) {
				high = append(high, src)
			} else {
				low = append(low, src)
			}
		}
		var out []Query
		if len(high) > 0 {
			out = append(out, Query{
				Kind:            QueryGroupAndSourceSpecific,
				Version:         version,
				Querier:         r.cfg.RouterAddress,
				Group:           ev.group,
				Sources:         uniqueSources(high),
				Suppress:        true,
				MaxResponseCode: r.maxResponseCodeLocked(version),
				MaxResponseTime: r.cfg.QueryResponseInterval,
				Time:            r.now,
				Retransmission:  ev.retrans,
			})
		}
		if len(low) > 0 {
			out = append(out, Query{
				Kind:            QueryGroupAndSourceSpecific,
				Version:         version,
				Querier:         r.cfg.RouterAddress,
				Group:           ev.group,
				Sources:         uniqueSources(low),
				Suppress:        false,
				MaxResponseCode: r.maxResponseCodeLocked(version),
				MaxResponseTime: r.cfg.QueryResponseInterval,
				Time:            r.now,
				Retransmission:  ev.retrans,
			})
		}
		return out
	case eventGroupQuery:
		if ev.generation != r.groupQueryGeneration[ev.group] {
			return nil
		}
		g := r.groups[ev.group]
		if g == nil || g.mode != FilterModeExclude {
			return nil
		}
		lmqt := r.now.Add(r.cfg.LastMemberQueryTime)
		return []Query{{
			Kind:            QueryGroupSpecific,
			Version:         version,
			Querier:         r.cfg.RouterAddress,
			Group:           ev.group,
			Suppress:        g.groupExpiry.After(lmqt),
			MaxResponseCode: r.maxResponseCodeLocked(version),
			MaxResponseTime: r.cfg.QueryResponseInterval,
			Time:            r.now,
			Retransmission:  ev.retrans,
		}}
	case eventGeneralQuery:
		q := r.generalQueryLocked()
		q.Retransmission = ev.retrans
		return []Query{q}
	}
	return nil
}

func (r *Router) expireTimersLocked() {
	now := r.now
	for group, g := range r.groups {
		for src, rec := range g.sources {
			if rec.expiry.IsZero() || rec.expiry.After(now) {
				continue
			}
			if g.mode == FilterModeInclude {
				delete(g.sources, src)
			} else {
				g.sources[src] = sourceRecord{}
			}
		}
		if g.mode == FilterModeInclude {
			if len(g.sources) == 0 {
				r.deleteGroupLocked(group)
			}
			continue
		}
		if !g.groupExpiry.IsZero() && !g.groupExpiry.After(now) {
			if until := g.hostCompatUntil(); until.After(now) {
				g.groupExpiry = until
				continue
			}
			active := r.activeSourceSetLocked(g)
			if len(active) == 0 {
				r.deleteGroupLocked(group)
				continue
			}
			next := make(map[Source]sourceRecord, len(active))
			for src, rec := range g.sources {
				if rec.expiry.After(now) {
					next[src] = rec
				}
			}
			g.mode = FilterModeInclude
			g.sources = next
			g.groupExpiry = time.Time{}
		}
	}
}

func (r *Router) generalBurstLocked() []Query {
	if !r.isQuerierLocked() {
		return nil
	}
	out := []Query{r.generalQueryLocked()}
	for i := 1; i < r.cfg.StartupQueryCount; i++ {
		at := r.now.Add(time.Duration(i) * r.cfg.StartupQueryInterval)
		r.events = append(r.events, queryEvent{at: at, kind: eventGeneralQuery, retrans: i})
	}
	return out
}

func (r *Router) generalQueryLocked() Query {
	return Query{
		Kind:            QueryGeneral,
		Version:         r.queryVersionLocked(),
		Querier:         r.cfg.RouterAddress,
		Suppress:        false,
		MaxResponseCode: r.maxResponseCodeLocked(r.queryVersionLocked()),
		MaxResponseTime: r.cfg.QueryResponseInterval,
		Time:            r.now,
		Retransmission:  0,
	}
}

func (r *Router) queryVersionLocked() uint8 {
	switch {
	case r.olderV1Querier.After(r.now):
		return IGMPv1
	case r.olderV2Querier.After(r.now):
		return IGMPv2
	default:
		return IGMPv3
	}
}

func (r *Router) maxResponseCodeLocked(version uint8) uint8 {
	if version == IGMPv1 {
		// The field is unused in IGMPv1 and is interpreted as 10 seconds.
		return 0
	}
	return EncodeMaxResponseCode(r.cfg.QueryResponseInterval)
}

// ShouldForward answers the forwarding/pruning question for one (S,G) flow.
func (r *Router) ShouldForward(source Source, group Group) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	g := r.groups[group]
	if g == nil || !source.IsValid() {
		return false
	}
	switch g.mode {
	case FilterModeInclude:
		rec, ok := g.sources[source]
		return ok && rec.expiry.After(r.now)
	case FilterModeExclude:
		rec, ok := g.sources[source]
		return !ok || !rec.expiry.IsZero()
	default:
		return false
	}
}

// ForwardSG is an alias for ShouldForward.
func (r *Router) ForwardSG(source Source, group Group) bool {
	return r.ShouldForward(source, group)
}

// Allow is an alias for ShouldForward.
func (r *Router) Allow(source Source, group Group) bool {
	return r.ShouldForward(source, group)
}

// ShouldForwardGroup answers the (*,G) forwarding/pruning question.
func (r *Router) ShouldForwardGroup(group Group) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	g := r.groups[group]
	if g == nil {
		return false
	}
	if g.mode == FilterModeExclude {
		return true
	}
	return r.activeSourcesLocked(g) > 0
}

// ForwardGroup is an alias for ShouldForwardGroup.
func (r *Router) ForwardGroup(group Group) bool {
	return r.ShouldForwardGroup(group)
}

// HasGroup reports whether a group state exists.
func (r *Router) HasGroup(group Group) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	_, ok := r.groups[group]
	return ok
}

// GroupState returns a snapshot of the state for group.
func (r *Router) GroupState(group Group) (GroupState, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	g := r.groups[group]
	if g == nil {
		return GroupState{}, false
	}
	snapshot := GroupState{
		Group:                 group,
		FilterMode:            g.mode,
		Mode:                  g.mode,
		GroupTimer:            remaining(g.groupExpiry, r.now),
		GroupExpiresAt:        g.groupExpiry,
		Compatibility:         g.hostCompat(r.now),
		OlderVersionHostTimer: remaining(g.hostCompatUntil(), r.now),
	}
	for src, rec := range g.sources {
		timer := remaining(rec.expiry, r.now)
		snapshot.Sources = append(snapshot.Sources, SourceState{
			Source:    src,
			Timer:     timer,
			ExpiresAt: rec.expiry,
			Excluded:  rec.expiry.IsZero(),
		})
		snapshot.SourceList = append(snapshot.SourceList, src)
		if rec.expiry.IsZero() {
			snapshot.Y = append(snapshot.Y, src)
		} else {
			snapshot.X = append(snapshot.X, src)
		}
	}
	sort.Slice(snapshot.Sources, func(i, j int) bool {
		return snapshot.Sources[i].Source.Compare(snapshot.Sources[j].Source) < 0
	})
	sort.Slice(snapshot.SourceList, func(i, j int) bool {
		return snapshot.SourceList[i].Compare(snapshot.SourceList[j]) < 0
	})
	sort.Slice(snapshot.X, func(i, j int) bool { return snapshot.X[i].Compare(snapshot.X[j]) < 0 })
	sort.Slice(snapshot.Y, func(i, j int) bool { return snapshot.Y[i].Compare(snapshot.Y[j]) < 0 })
	return snapshot, true
}

// State is an alias for GroupState.
func (r *Router) State(group Group) (GroupState, bool) {
	return r.GroupState(group)
}

// GetGroup is an alias for GroupState.
func (r *Router) GetGroup(group Group) (GroupState, bool) {
	return r.GroupState(group)
}

// GetState is an alias for GroupState.
func (r *Router) GetState(group Group) (GroupState, bool) {
	return r.GroupState(group)
}

// Groups returns all group addresses with state.
func (r *Router) Groups() []Group {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]Group, 0, len(r.groups))
	for group := range r.groups {
		out = append(out, group)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Compare(out[j]) < 0 })
	return out
}

// PendingQueries returns a snapshot of future scheduled transmissions.
func (r *Router) PendingQueries() []Query {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]Query, 0, len(r.events))
	for _, ev := range r.events {
		q := Query{
			Kind:            QueryGeneral,
			Version:         r.queryVersionLocked(),
			Querier:         r.cfg.RouterAddress,
			Group:           ev.group,
			Sources:         append([]Source(nil), ev.sources...),
			MaxResponseTime: r.cfg.QueryResponseInterval,
			MaxResponseCode: r.maxResponseCodeLocked(r.queryVersionLocked()),
			Time:            ev.at,
			Retransmission:  ev.retrans,
		}
		switch ev.kind {
		case eventSourceQuery:
			q.Kind = QueryGroupAndSourceSpecific
		case eventGroupQuery:
			q.Kind = QueryGroupSpecific
		}
		out = append(out, q)
	}
	sort.SliceStable(out, func(i, j int) bool { return out[i].Time.Before(out[j].Time) })
	return out
}

func remaining(until, now time.Time) time.Duration {
	if until.IsZero() || !until.After(now) {
		return 0
	}
	return until.Sub(now)
}
