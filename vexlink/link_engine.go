package vexlink

import (
	"fmt"
	"sort"
)

// evaluateConfig simulates the link for one signed candidate configuration.
// It returns the full trace needed for the certificate and its re-check.
func evaluateConfig(b *verifiedBundle, cfg *CandidateConfig, allowed bool) (*ConfigResult, error) {
	s := newLinkState(b, cfg, allowed, b.link.MarkedObjects)
	result := &ConfigResult{
		ConfigDigest: append(Hex(nil), cfg.Digest...),
		ConfigName:   cfg.Name,
		Allowed:      allowed,
	}

	for _, root := range b.link.Entries {
		if err := s.addEntry(root); err != nil {
			return nil, err
		}
	}

	if err := s.extractClosure(); err != nil {
		return nil, err
	}
	result.ConditionTrace = s.conditions
	result.Extraction = s.steps
	result.ExtractedObjects = s.extractedObjectIDs()
	result.EvidenceGaps = append(result.EvidenceGaps, s.gaps...)

	if len(s.unresolvedStrong) > 0 {
		result.Verdict = s.linkFailureVerdict()
		result.Reasons = append(result.Reasons,
			fmt.Sprintf("unresolved strong references: %s", sortedKeys(s.unresolvedStrong)))
		result.BindingCases = nil
		return result, nil
	}

	cases, err := s.enumerateBindings()
	if err != nil {
		result.Verdict = s.linkFailureVerdict()
		result.Reasons = append(result.Reasons, err.Error())
		return result, nil
	}
	result.BindingCases = cases

	if !allowed {
		result.Verdict = VerdictDisallowed
		result.Reasons = append(result.Reasons, "configuration is not in the deployer allow-list")
		return result, nil
	}
	verdict, reasons := s.classify(cases)
	result.Verdict = verdict
	result.Reasons = reasons
	return result, nil
}

// linkFailureVerdict keeps an evidence gap dominant over a link failure: a
// missing signature must surface as unknown rather than being hidden behind a
// derived "not linkable" result.
func (s *linkState) linkFailureVerdict() string {
	if !s.allowed {
		return VerdictDisallowed
	}
	if len(s.gaps) > 0 {
		return VerdictUnknown
	}
	return VerdictNotLinkable
}

// extractClosure repeats ordered group scans until no further member is
// extracted. Only strong unresolved references drive extraction; a weak
// undefined reference never pulls an archive member. Indirect references are
// only honoured once their owning object has been retained.
func (s *linkState) extractClosure() error {
	progress := true
	for progress {
		progress = false
		for groupIndex, group := range s.bundle.link.Groups {
			manifest, ok := s.bundle.archives[group.ArchiveID]
			if !ok {
				s.gaps = append(s.gaps, fmt.Sprintf("archive %s: missing signed manifest", group.ArchiveID))
				continue
			}
			for memberIndex, member := range manifest.Members {
				if _, done := s.extracted[hexKey(member.MemberDigest)]; done {
					continue
				}
				summary, gap := s.requireSummary(member)
				if gap != "" {
					s.gaps = append(s.gaps, gap)
					continue
				}
				if !sameObjectID(member.ObjectID, summary.ObjectID) {
					s.gaps = append(s.gaps, fmt.Sprintf(
						"archive %s member %d: manifest object identity does not match signed summary",
						group.ArchiveID, memberIndex))
					continue
				}
				symbol := s.matchingUnresolved(summary)
				if symbol == "" {
					continue
				}
				retained := &extractedMember{
					archiveID:    group.ArchiveID,
					memberIndex:  memberIndex,
					memberDigest: append(Hex(nil), member.MemberDigest...),
					objectID:     summary.ObjectID,
					summary:      summary,
				}
				s.extracted[hexKey(member.MemberDigest)] = retained
				s.steps = append(s.steps, ExtractionStep{
					GroupIndex:   groupIndex,
					ArchiveID:    group.ArchiveID,
					MemberIndex:  memberIndex,
					MemberDigest: append(Hex(nil), member.MemberDigest...),
					ResolvedBy:   symbol,
				})
				delete(s.pendingStrong, symbol)
				delete(s.pendingWeak, symbol)
				if err := s.introduceRefs(retained); err != nil {
					return err
				}
				progress = true
			}
		}
	}

	s.unresolvedStrong = map[string]bool{}
	for name := range s.pendingStrong {
		s.unresolvedStrong[name] = true
	}
	return nil
}

func (s *linkState) requireSummary(member ArchiveMember) (*ObjectSummary, string) {
	summary, ok := s.bundle.summaries[hexKey(member.MemberDigest)]
	if !ok {
		return nil, fmt.Sprintf("member %s: missing signed object summary", hexKey(member.MemberDigest))
	}
	return summary, ""
}

// matchingUnresolved returns a strong unresolved symbol this member defines,
// mirroring the archive rule that a member is retained only when it satisfies
// a currently unresolved strong reference.
func (s *linkState) matchingUnresolved(summary *ObjectSummary) string {
	for _, def := range summary.Defines {
		if s.pendingStrong[def.Name] {
			return def.Name
		}
	}
	return ""
}

func (s *linkState) introduceRefs(member *extractedMember) error {
	for _, ref := range member.summary.Refs {
		active, err := s.evalCond(ref.Name, ref.When, member.objectID)
		if err != nil {
			return err
		}
		if !active {
			continue
		}
		if s.isDefinedByExtracted(ref.Name) {
			continue
		}
		if ref.Kind == RefWeak {
			s.pendingWeak[ref.Name] = true
			continue
		}
		s.pendingStrong[ref.Name] = true
	}
	return nil
}

func (s *linkState) isDefinedByExtracted(name string) bool {
	for _, member := range s.extracted {
		for _, def := range member.summary.Defines {
			if def.Name == name {
				return true
			}
		}
	}
	return false
}

func (s *linkState) extractedObjectIDs() []ObjectID {
	ids := make([]ObjectID, 0, len(s.extracted))
	for _, member := range s.extracted {
		ids = append(ids, member.objectID)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i].Key() < ids[j].Key() })
	return ids
}

func sameObjectID(a, b ObjectID) bool {
	return a.Compiler == b.Compiler && a.Source.Equal(b.Source) && a.CompileCfg.Equal(b.CompileCfg)
}

func sortedKeys(set map[string]bool) []string {
	out := make([]string, 0, len(set))
	for k := range set {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}
