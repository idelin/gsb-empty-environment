package xdsdelta

import "sort"

// Subscription is the tracked subscription set for one connection and type.
// Wildcard is the special "*" subscription; Explicit contains concrete names.
// The effective desired set is the union of wildcard graph resources and the
// explicitly requested names.
type Subscription struct {
	Type     ResourceType
	Wildcard bool
	Explicit map[string]struct{}
}

func newSubscription(t ResourceType) *Subscription {
	return &Subscription{Type: t, Explicit: make(map[string]struct{})}
}

// applyDeltaOperations applies the incremental subscribe/unsubscribe lists from
// one DeltaDiscoveryRequest. Operations are applied subscribe-first so a request
// containing both lists has a deterministic final state.
func (s *Subscription) applyDeltaOperations(request DeltaRequest) (subscribed []string, unsubscribed []string) {
	for _, name := range request.Subscribe {
		subscribed = append(subscribed, name)
		if name == WildcardName {
			s.Wildcard = true
			continue
		}
		if s.Explicit == nil {
			s.Explicit = make(map[string]struct{})
		}
		s.Explicit[name] = struct{}{}
	}

	for _, name := range request.Unsubscribe {
		unsubscribed = append(unsubscribed, name)
		if name == WildcardName {
			s.Wildcard = false
			continue
		}
		delete(s.Explicit, name)
	}
	return subscribed, unsubscribed
}

// requestedRefs returns every requested identity, including explicit names that
// do not currently exist. Wildcard expansion happens against a graph snapshot.
func (s *Subscription) requestedRefs(snapshot GraphSnapshot) []Ref {
	refs := make([]Ref, 0, len(s.Explicit))
	seen := make(map[Ref]struct{})
	add := func(ref Ref) {
		if _, ok := seen[ref]; ok {
			return
		}
		seen[ref] = struct{}{}
		refs = append(refs, ref)
	}

	if s.Wildcard {
		for _, resource := range snapshot.TypeResources(s.Type) {
			add(resource.Ref())
		}
	}
	for name := range s.Explicit {
		add(Ref{Type: s.Type, Name: name})
	}
	sortRefs(refs)
	return refs
}

// view returns a sorted immutable view.
func (s *Subscription) view() SubscriptionView {
	names := make([]string, 0, len(s.Explicit))
	for name := range s.Explicit {
		names = append(names, name)
	}
	sort.Strings(names)
	return SubscriptionView{Type: s.Type, Wildcard: s.Wildcard, Explicit: names}
}
