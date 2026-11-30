package vexlink

import (
	"fmt"
	"sort"
)

type provider struct {
	object ObjectID
	def    SymbolDef
}

type bindingChoice struct {
	kind      string
	symbol    string
	group     string
	providers []provider
}

// enumerateBindings expands every legal final binding. Choose-one groups are
// resolved as an indivisible unit and weak symbols are enumerated only when
// more than one weak provider remains; a strong provider always dominates.
func (s *linkState) enumerateBindings() ([]BindingCase, error) {
	defsBySymbol := map[string][]provider{}
	for _, member := range s.sortedExtracted() {
		for _, def := range member.summary.Defines {
			defsBySymbol[def.Name] = append(defsBySymbol[def.Name], provider{
				object: member.objectID,
				def:    def,
			})
		}
	}

	groupSymbols := map[string]map[string]bool{}
	for symbol, providers := range defsBySymbol {
		for _, p := range providers {
			if p.def.Kind == SymbolGroup {
				if groupSymbols[p.def.Group] == nil {
					groupSymbols[p.def.Group] = map[string]bool{}
				}
				groupSymbols[p.def.Group][symbol] = true
			}
		}
	}

	groupNames := make([]string, 0, len(groupSymbols))
	for name := range groupSymbols {
		groupNames = append(groupNames, name)
	}
	sort.Strings(groupNames)

	var choices []bindingChoice

	for _, groupName := range groupNames {
		symbols := groupSymbols[groupName]
		groupProviders := s.groupProviders(groupName, defsBySymbol)
		var legal []provider
		for _, candidate := range groupProviders {
			if s.providerCoversGroup(candidate.object, groupName, symbols) {
				legal = append(legal, candidate)
			}
		}
		if len(legal) == 0 {
			return nil, fmt.Errorf("comdat group %q has no provider covering all its symbols", groupName)
		}
		choices = append(choices, bindingChoice{kind: "group", group: groupName, providers: dedupeProviders(legal)})
	}

	// A group with a single retained provider has no choice to enumerate,
	// but its symbols still have to land in every final binding map.
	singleGroupSymbols := map[string]provider{}
	for groupName, symbols := range groupSymbols {
		providers := dedupeProviders(s.groupProviders(groupName, defsBySymbol))
		if len(providers) != 1 {
			continue
		}
		for symbol := range symbols {
			for _, candidate := range defsBySymbol[symbol] {
				if candidate.def.Kind == SymbolGroup && candidate.def.Group == groupName &&
					sameObjectID(candidate.object, providers[0].object) {
					singleGroupSymbols[symbol] = candidate
				}
			}
		}
	}

	symbolNames := make([]string, 0, len(defsBySymbol))
	for symbol := range defsBySymbol {
		symbolNames = append(symbolNames, symbol)
	}
	sort.Strings(symbolNames)

	for _, symbol := range symbolNames {
		providers := defsBySymbol[symbol]
		if providers[0].def.Kind == SymbolGroup {
			// Choose-one symbols are handled exclusively by group selection.
			continue
		}
		if len(providers) == 1 {
			continue
		}
		strong, weak := partitionProviders(providers)
		switch {
		case len(strong) > 1:
			return nil, fmt.Errorf("symbol %q has multiple strong definitions", symbol)
		case len(strong) == 1:
			// A strong implementation replaces every same-named weak one.
			continue
		default:
			if len(weak) > 1 {
				choices = append(choices, bindingChoice{kind: "weak", symbol: symbol, providers: weak})
			}
		}
	}

	return s.expandChoices(choices, singleGroupSymbols, defsBySymbol, symbolNames), nil
}

func (s *linkState) groupProviders(group string, defs map[string][]provider) []provider {
	seen := map[string]bool{}
	var out []provider
	for _, providers := range defs {
		for _, p := range providers {
			if p.def.Kind == SymbolGroup && p.def.Group == group && !seen[p.object.Key()] {
				seen[p.object.Key()] = true
				out = append(out, p)
			}
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i].object.Key() < out[j].object.Key() })
	return out
}

func (s *linkState) providerCoversGroup(object ObjectID, group string, symbols map[string]bool) bool {
	member := s.extracted[objectKeyInState(s, object)]
	if member == nil {
		return false
	}
	covered := map[string]bool{}
	for _, def := range member.summary.Defines {
		if def.Kind == SymbolGroup && def.Group == group {
			covered[def.Name] = true
		}
	}
	for symbol := range symbols {
		if !covered[symbol] {
			return false
		}
	}
	return true
}

func objectKeyInState(s *linkState, object ObjectID) string {
	for key, member := range s.extracted {
		if sameObjectID(member.objectID, object) {
			return key
		}
	}
	return ""
}

func partitionProviders(in []provider) (strong, weak []provider) {
	for _, p := range in {
		switch p.def.Kind {
		case SymbolStrong, SymbolGroup:
			strong = append(strong, p)
		case SymbolWeak:
			weak = append(weak, p)
		}
	}
	return strong, weak
}

func dedupeProviders(in []provider) []provider {
	seen := map[string]bool{}
	var out []provider
	for _, p := range in {
		if !seen[p.object.Key()] {
			seen[p.object.Key()] = true
			out = append(out, p)
		}
	}
	return out
}

func (s *linkState) expandChoices(choices []bindingChoice, singleGroupSymbols map[string]provider, defs map[string][]provider, allSymbols []string) []BindingCase {
	base := map[string]provider{}
	for _, symbol := range allSymbols {
		providers := defs[symbol]
		if len(providers) > 0 && providers[0].def.Kind == SymbolGroup {
			continue
		}
		if len(providers) == 1 {
			base[symbol] = providers[0]
			continue
		}
		strong, weak := partitionProviders(providers)
		if len(strong) == 1 {
			base[symbol] = strong[0]
		} else if len(weak) == 1 {
			base[symbol] = weak[0]
		}
	}

	var combos []map[string]provider
	var walk func(int, map[string]provider)
	walk = func(index int, selected map[string]provider) {
		if index == len(choices) {
			clone := map[string]provider{}
			for k, v := range selected {
				clone[k] = v
			}
			combos = append(combos, clone)
			return
		}
		choice := choices[index]
		for _, p := range choice.providers {
			next := map[string]provider{}
			for k, v := range selected {
				next[k] = v
			}
			if choice.kind == "group" {
				next["group:"+choice.group] = p
			} else {
				next["weak:"+choice.symbol] = p
			}
			walk(index+1, next)
		}
	}
	walk(0, map[string]provider{})

	seenBindings := map[string]bool{}
	var cases []BindingCase
	for _, combo := range combos {
		binding := cloneProviders(base)
		for symbol, provider := range singleGroupSymbols {
			binding[symbol] = provider
		}
		groupSel := map[string]string{}
		weakSel := map[string]string{}
		for key, p := range combo {
			if len(key) > 6 && key[:6] == "group:" {
				groupName := key[6:]
				groupSel[groupName] = p.object.Key()
				for symbol, providers := range defs {
					for _, candidate := range providers {
						if candidate.def.Kind == SymbolGroup &&
							candidate.def.Group == groupName &&
							sameObjectID(candidate.object, p.object) {
							binding[symbol] = candidate
						}
					}
				}
				continue
			}
			if len(key) > 5 && key[:5] == "weak:" {
				symbol := key[5:]
				weakSel[symbol] = p.object.Key()
				binding[symbol] = p
			}
		}

		bindingKey := canonicalBindingKey(binding)
		if seenBindings[bindingKey] {
			continue
		}
		seenBindings[bindingKey] = true

		reached, marked := s.reachability(binding)
		cases = append(cases, BindingCase{
			CaseID:          len(cases),
			SymbolProviders: providerMap(binding),
			ReachedObjects:  reached,
			ReachedMarked:   marked,
			GroupSelections: groupSel,
			WeakSelections:  weakSel,
		})
	}
	sort.Slice(cases, func(i, j int) bool { return cases[i].CaseID < cases[j].CaseID })
	return cases
}

func cloneProviders(in map[string]provider) map[string]provider {
	out := make(map[string]provider, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}

func providerMap(in map[string]provider) map[string]string {
	out := make(map[string]string, len(in))
	for symbol, p := range in {
		out[symbol] = p.object.Key()
	}
	return out
}

func canonicalBindingKey(binding map[string]provider) string {
	symbols := make([]string, 0, len(binding))
	for symbol := range binding {
		symbols = append(symbols, symbol)
	}
	sort.Strings(symbols)
	key := ""
	for _, symbol := range symbols {
		key += symbol + "=" + binding[symbol].object.Key() + ";"
	}
	return key
}

func (s *linkState) sortedExtracted() []*extractedMember {
	out := make([]*extractedMember, 0, len(s.extracted))
	for _, member := range s.extracted {
		out = append(out, member)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].objectID.Key() < out[j].objectID.Key() })
	return out
}

// reachability walks the final binding graph from active entry roots. Both
// direct and indirect references of retained objects are followed, but an
// indirect reference contributes only because its owner is actually linked.
func (s *linkState) reachability(binding map[string]provider) ([]string, []string) {
	roots := map[string]bool{}
	for _, root := range s.bundle.link.Entries {
		if !s.conditionActiveForReach(root.When) {
			continue
		}
		if provider, ok := binding[root.Name]; ok {
			roots[provider.object.Key()] = true
		}
	}

	visited := map[string]bool{}
	queue := make([]string, 0, len(roots))
	for key := range roots {
		queue = append(queue, key)
	}
	for len(queue) > 0 {
		key := queue[0]
		queue = queue[1:]
		if visited[key] {
			continue
		}
		visited[key] = true
		member := s.extractedByObjectKey(key)
		if member == nil {
			continue
		}
		for _, ref := range member.summary.Refs {
			if !s.conditionActiveForReach(ref.When) {
				continue
			}
			if provider, ok := binding[ref.Name]; ok && !visited[provider.object.Key()] {
				queue = append(queue, provider.object.Key())
			}
		}
	}

	reached := make([]string, 0, len(visited))
	var marked []string
	for key := range visited {
		reached = append(reached, key)
		if _, ok := s.marked[key]; ok {
			marked = append(marked, key)
		}
	}
	sort.Strings(reached)
	sort.Strings(marked)
	return reached, marked
}

func (s *linkState) conditionActiveForReach(when string) bool {
	if when == "" {
		return true
	}
	active, err := ConditionActive(when, s.cfg.Tags)
	return err == nil && active
}

func (s *linkState) extractedByObjectKey(objectKey string) *extractedMember {
	for _, member := range s.extracted {
		if member.objectID.Key() == objectKey {
			return member
		}
	}
	return nil
}

func (s *linkState) classify(cases []BindingCase) (string, []string) {
	if len(cases) == 0 {
		return VerdictNotLinkable, []string{"no legal binding produced"}
	}
	var affected []string
	for _, bindingCase := range cases {
		if len(bindingCase.ReachedMarked) > 0 {
			affected = append(affected, fmt.Sprintf("binding case %d reaches %s",
				bindingCase.CaseID, bindingCase.ReachedMarked))
		}
	}
	if len(affected) > 0 {
		return VerdictAffected, affected
	}
	if len(s.gaps) > 0 {
		return VerdictUnknown, append([]string{}, s.gaps...)
	}
	return VerdictNotAffected, []string{
		fmt.Sprintf("all %d legal binding(s) keep every marked object identity unreachable", len(cases)),
	}
}
