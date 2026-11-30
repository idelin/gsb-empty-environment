package certmigration

import (
	"errors"
	"fmt"
	"sort"
	"strings"
)

func validateSpec(spec *MigrationSpec) error {
	if spec == nil {
		return errors.New("migration spec is nil")
	}
	var problems []string

	if len(spec.Updates) > MaxUpdates {
		problems = append(problems, fmt.Sprintf("at most %d updates are allowed", MaxUpdates))
	}
	const validFeatureMask FeatureMask = 1<<MaxFeatures - 1

	certByID := make(map[CertificateID]Certificate, len(spec.Certificates))
	for _, cert := range spec.Certificates {
		if cert.ID == "" {
			problems = append(problems, "certificate id is empty")
			continue
		}
		if _, exists := certByID[cert.ID]; exists {
			problems = append(problems, fmt.Sprintf("duplicate certificate id %q", cert.ID))
			continue
		}
		certByID[cert.ID] = cert
	}

	keySeen := make(map[KeyID]bool)
	for _, key := range spec.BannedKeys {
		if key == "" {
			problems = append(problems, "banned key id is empty")
		} else if keySeen[key] {
			problems = append(problems, fmt.Sprintf("duplicate banned key id %q", key))
		}
		keySeen[key] = true
	}

	updateByID := make(map[UpdateID]Update, len(spec.Updates))
	for _, update := range spec.Updates {
		if update.ID == "" {
			problems = append(problems, "update id is empty")
			continue
		}
		if _, exists := updateByID[update.ID]; exists {
			problems = append(problems, fmt.Sprintf("duplicate update id %q", update.ID))
			continue
		}
		updateByID[update.ID] = update
	}

	for _, update := range spec.Updates {
		depSeen := make(map[UpdateID]bool)
		for _, dep := range update.DependsOn {
			if dep == update.ID {
				problems = append(problems, fmt.Sprintf("update %q depends on itself", update.ID))
			} else if _, exists := updateByID[dep]; !exists {
				problems = append(problems, fmt.Sprintf("update %q depends on unknown update %q", update.ID, dep))
			} else if depSeen[dep] {
				problems = append(problems, fmt.Sprintf("update %q has duplicate dependency %q", update.ID, dep))
			}
			depSeen[dep] = true
		}
	}

	initialAlgorithms := make(map[Algorithm]bool)
	for _, algorithm := range spec.InitialAlgorithms {
		if algorithm == "" {
			problems = append(problems, "initial algorithm is empty")
		} else if initialAlgorithms[algorithm] {
			problems = append(problems, fmt.Sprintf("duplicate initial algorithm %q", algorithm))
		}
		initialAlgorithms[algorithm] = true
	}

	retired := make(map[Algorithm]bool)
	updates := append([]Update(nil), spec.Updates...)
	sort.Slice(updates, func(i, j int) bool { return updates[i].ID < updates[j].ID })
	for _, update := range updates {
		algSeen := make(map[Algorithm]bool)
		for _, algorithm := range update.RetireAlgorithms {
			if algorithm == "" {
				problems = append(problems, fmt.Sprintf("update %q retires an empty algorithm", update.ID))
			} else if !initialAlgorithms[algorithm] {
				problems = append(problems, fmt.Sprintf("update %q retires unknown algorithm %q", update.ID, algorithm))
			} else if retired[algorithm] || algSeen[algorithm] {
				problems = append(problems, fmt.Sprintf("algorithm %q is retired more than once", algorithm))
			}
			algSeen[algorithm] = true
			retired[algorithm] = true
		}
	}

	for i, edge := range spec.Edges {
		if edge.Issuer == "" || edge.Subject == "" || edge.Algorithm == "" {
			problems = append(problems, fmt.Sprintf("edge %d has an empty issuer, subject, or algorithm", i))
			continue
		}
		if _, exists := certByID[edge.Issuer]; !exists {
			problems = append(problems, fmt.Sprintf("edge %d issuer %q is unknown", i, edge.Issuer))
		}
		if _, exists := certByID[edge.Subject]; !exists {
			problems = append(problems, fmt.Sprintf("edge %d subject %q is unknown", i, edge.Subject))
		}
		if !initialAlgorithms[edge.Algorithm] {
			problems = append(problems, fmt.Sprintf("edge %d uses unknown algorithm %q", i, edge.Algorithm))
		}
		if edge.RequiredFeatures&edge.ForbiddenFeatures != 0 {
			problems = append(problems, fmt.Sprintf("edge %d requires and forbids the same feature", i))
		}
		if edge.RequiredFeatures > validFeatureMask || edge.ForbiddenFeatures > validFeatureMask {
			problems = append(problems, fmt.Sprintf("edge %d uses a feature above bit %d", i, MaxFeatures-1))
		}
	}
	edgeSeen := make(map[PathEdge]bool)
	for i, edge := range spec.Edges {
		key := PathEdge{Subject: edge.Subject, Issuer: edge.Issuer, Algorithm: edge.Algorithm}
		if edgeSeen[key] {
			problems = append(problems, fmt.Sprintf("edge %d duplicates issuer, subject, and algorithm of an earlier edge", i))
		}
		edgeSeen[key] = true
	}

	groupSeen := make(map[GroupID]bool)
	for _, group := range spec.AnchorGroups {
		if group.ID == "" {
			problems = append(problems, "anchor group id is empty")
		} else if groupSeen[group.ID] {
			problems = append(problems, fmt.Sprintf("duplicate anchor group id %q", group.ID))
		}
		groupSeen[group.ID] = true
		if group.RequiredFeatures&group.ForbiddenFeatures != 0 {
			problems = append(problems, fmt.Sprintf("anchor group %q requires and forbids the same feature", group.ID))
		}
		if group.RequiredFeatures > validFeatureMask || group.ForbiddenFeatures > validFeatureMask {
			problems = append(problems, fmt.Sprintf("anchor group %q uses a feature above bit %d", group.ID, MaxFeatures-1))
		}
		if group.IntroducedBy != "" {
			if _, exists := updateByID[group.IntroducedBy]; !exists {
				problems = append(problems, fmt.Sprintf("anchor group %q has unknown introduction update %q", group.ID, group.IntroducedBy))
			}
		}
		if group.RetiredBy != "" {
			if _, exists := updateByID[group.RetiredBy]; !exists {
				problems = append(problems, fmt.Sprintf("anchor group %q has unknown retirement update %q", group.ID, group.RetiredBy))
			}
		}
		if group.IntroducedBy != "" && group.IntroducedBy == group.RetiredBy {
			problems = append(problems, fmt.Sprintf("anchor group %q is introduced and retired by the same update", group.ID))
		}
		anchorSeen := make(map[CertificateID]bool)
		for _, anchor := range group.Anchors {
			if _, exists := certByID[anchor]; !exists {
				problems = append(problems, fmt.Sprintf("anchor group %q contains unknown certificate %q", group.ID, anchor))
			} else if anchorSeen[anchor] {
				problems = append(problems, fmt.Sprintf("anchor group %q contains duplicate certificate %q", group.ID, anchor))
			}
			anchorSeen[anchor] = true
		}
	}

	if spec.ClientPolicy.RequiredFeatures&spec.ClientPolicy.ForbiddenFeatures != 0 {
		problems = append(problems, "client policy requires and forbids the same feature")
	}
	if spec.ClientPolicy.RequiredFeatures > validFeatureMask || spec.ClientPolicy.ForbiddenFeatures > validFeatureMask {
		problems = append(problems, fmt.Sprintf("client policy uses a feature above bit %d", MaxFeatures-1))
	}
	clientSeen := make(map[FeatureMask]bool)
	for _, client := range spec.ClientPolicy.AllowedMasks {
		if client > validFeatureMask {
			problems = append(problems, fmt.Sprintf("client mask %#04x uses a feature above bit %d", client, MaxFeatures-1))
		}
		if !featuresCompatible(spec.ClientPolicy.RequiredFeatures, spec.ClientPolicy.ForbiddenFeatures, client) {
			problems = append(problems, fmt.Sprintf("client mask %#04x does not satisfy client policy", client))
		} else if clientSeen[client] {
			problems = append(problems, fmt.Sprintf("duplicate client mask %#04x", client))
		}
		clientSeen[client] = true
	}

	targetSeen := make(map[TargetID]bool)
	for _, target := range spec.Targets {
		if target.ID == "" {
			problems = append(problems, "target id is empty")
		} else if targetSeen[target.ID] {
			problems = append(problems, fmt.Sprintf("duplicate target id %q", target.ID))
		}
		targetSeen[target.ID] = true
		cert, exists := certByID[target.Leaf]
		if !exists {
			problems = append(problems, fmt.Sprintf("target %q has unknown leaf %q", target.ID, target.Leaf))
			continue
		}
		if !certAllowsPurpose(cert, target.Purpose) {
			problems = append(problems, fmt.Sprintf("target %q leaf %q does not allow purpose %q", target.ID, target.Leaf, target.Purpose))
		}
	}

	if len(spec.ClientPolicy.AllowedMasks) == 0 {
		problems = append(problems, "client policy must explicitly list at least one legal mask")
	}
	if len(spec.Targets) == 0 {
		problems = append(problems, "at least one target is required")
	}
	if len(spec.AnchorGroups) == 0 {
		problems = append(problems, "at least one anchor group is required")
	}

	if len(problems) > 0 {
		return errors.New(strings.Join(problems, "; "))
	}
	if cycle := findUpdateCycle(spec.Updates); cycle != "" {
		return errors.New(cycle)
	}
	return nil
}

func findUpdateCycle(updates []Update) string {
	dependencies := make(map[UpdateID][]UpdateID, len(updates))
	for _, update := range updates {
		dependencies[update.ID] = append([]UpdateID(nil), update.DependsOn...)
	}
	visiting := make(map[UpdateID]bool)
	visited := make(map[UpdateID]bool)
	var walk func(UpdateID) []UpdateID
	walk = func(id UpdateID) []UpdateID {
		if visiting[id] {
			return []UpdateID{id}
		}
		if visited[id] {
			return nil
		}
		visiting[id] = true
		for _, dependency := range dependencies[id] {
			if cycle := walk(dependency); cycle != nil {
				return append(cycle, id)
			}
		}
		visiting[id] = false
		visited[id] = true
		return nil
	}
	ids := make([]UpdateID, 0, len(updates))
	for id := range dependencies {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	for _, id := range ids {
		if cycle := walk(id); cycle != nil {
			for i, j := 0, len(cycle)-1; i < j; i, j = i+1, j-1 {
				cycle[i], cycle[j] = cycle[j], cycle[i]
			}
			return fmt.Sprintf("update dependency cycle: %s", strings.Join(func() []string {
				labels := make([]string, len(cycle))
				for i, id := range cycle {
					labels[i] = string(id)
				}
				return labels
			}(), " -> "))
		}
	}
	return ""
}

func featuresCompatible(required, forbidden, client FeatureMask) bool {
	return client&required == required && client&forbidden == 0
}

func certAllowsPurpose(cert Certificate, purpose Purpose) bool {
	for _, allowed := range cert.Purposes {
		if allowed == purpose {
			return true
		}
	}
	return false
}
