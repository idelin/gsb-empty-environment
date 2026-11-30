package vexlink

import (
	"crypto/ed25519"
	"fmt"
	"sort"
)

// Certificate is the independently acceptable VEX proof. A verifier only
// needs this document, the original signed evidence and the trusted host/VEX
// keys to recompute every decision from scratch.
type Certificate struct {
	Schema        string         `json:"schema"`
	ManifestID    string         `json:"manifest_id"`
	TopVerdict    string         `json:"top_verdict"`
	Summary       string         `json:"summary"`
	Reasons       []string       `json:"reasons"`
	ConfigResults []ConfigResult `json:"config_results"`
	// SharedMembers documents that one signed summary was reused for the
	// same member digest across configurations.
	SharedMembers []SharedMember `json:"shared_members"`
}

// SharedMember records cross-configuration evidence reuse.
type SharedMember struct {
	MemberDigest Hex      `json:"member_digest"`
	ObjectID     ObjectID `json:"object_id"`
	UsedByConfig []Hex    `json:"used_by_config"`
}

// BuildCertificate loads and verifies the signed evidence, simulates every
// allowed/linkable configuration and all its legal bindings, and returns a
// signed certificate envelope. No analyzed artifact is ever executed.
func BuildCertificate(in *Evidence, signerID string, priv ed25519.PrivateKey) (Envelope, *Certificate, error) {
	bundle, err := LoadEvidence(in)
	if err != nil {
		return Envelope{}, nil, err
	}

	cert := &Certificate{
		Schema:     TypeCertificate,
		ManifestID: bundle.link.ManifestID,
	}

	allowed := map[string]bool{}
	for _, digest := range bundle.link.AllowedDigests {
		allowed[hexKey(digest)] = true
	}

	digestOrder := append([]Hex(nil), bundle.link.ConfigDigests...)
	seenDigest := map[string]bool{}
	for _, digest := range digestOrder {
		key := hexKey(digest)
		if seenDigest[key] {
			return Envelope{}, nil, fmt.Errorf("link manifest lists duplicate config digest %s", key)
		}
		seenDigest[key] = true
		cfg, ok := bundle.configs[key]
		if !ok {
			// A legal configuration without a signed, valid statement must
			// be unknown, never silently treated as unreachable.
			cert.ConfigResults = append(cert.ConfigResults, ConfigResult{
				ConfigDigest: append(Hex(nil), digest...),
				Allowed:      allowed[key],
				Verdict:      VerdictUnknown,
				Reasons:      []string{"candidate configuration has no valid signed statement"},
				EvidenceGaps: []string{fmt.Sprintf("config %s: missing or invalid signed statement", key)},
			})
			continue
		}
		result, err := evaluateConfig(bundle, cfg, allowed[key])
		if err != nil {
			return Envelope{}, nil, fmt.Errorf("config %s: %w", cfg.Name, err)
		}
		cert.ConfigResults = append(cert.ConfigResults, *result)
	}

	cert.SharedMembers = computeSharedMembers(bundle, cert.ConfigResults)
	cert.TopVerdict, cert.Summary, cert.Reasons = aggregate(bundle, cert.ConfigResults)

	env, err := SignEnvelope(TypeCertificate, signerID, cert, priv)
	if err != nil {
		return Envelope{}, nil, err
	}
	return env, cert, nil
}

// aggregate applies the acceptance rule: not_affected requires every allowed,
// linkable configuration and every legal weak binding to avoid all marked
// object identities. A signed-evidence gap forces unknown.
func aggregate(bundle *verifiedBundle, results []ConfigResult) (string, string, []string) {
	var reasons []string
	hasAllowedLinkable := false
	unknown := false
	affected := false

	for _, result := range results {
		if !result.Allowed {
			reasons = append(reasons, fmt.Sprintf("config %s: disallowed by deployer", result.ConfigName))
			continue
		}
		switch result.Verdict {
		case VerdictAffected:
			affected = true
			reasons = append(reasons, result.Reasons...)
		case VerdictUnknown:
			unknown = true
			reasons = append(reasons, result.Reasons...)
		case VerdictNotLinkable:
			reasons = append(reasons, fmt.Sprintf("config %s: not linkable (%s)",
				result.ConfigName, joinOrEmpty(result.Reasons)))
		case VerdictNotAffected:
			hasAllowedLinkable = true
		}
	}

	switch {
	case affected:
		return VerdictAffected,
			"at least one legal binding reaches a marked vulnerable object identity",
			reasons
	case unknown:
		return VerdictUnknown,
			"a legal configuration lacks signed evidence or could not be fully proven",
			reasons
	case hasAllowedLinkable:
		return VerdictNotAffected,
			"every allowed linkable configuration and every legal weak binding keeps marked object identities unreachable",
			reasons
	default:
		return VerdictUnknown,
			"no allowed, linkable configuration could be established",
			reasons
	}
}

func joinOrEmpty(items []string) string {
	if len(items) == 0 {
		return "unspecified link failure"
	}
	return items[0]
}

func computeSharedMembers(bundle *verifiedBundle, results []ConfigResult) []SharedMember {
	usage := map[string][]Hex{}
	objects := map[string]ObjectID{}
	for _, result := range results {
		for _, step := range result.Extraction {
			key := hexKey(step.MemberDigest)
			usage[key] = append(usage[key], append(Hex(nil), result.ConfigDigest...))
			if summary, ok := bundle.summaries[key]; ok {
				objects[key] = summary.ObjectID
			}
		}
	}

	keys := make([]string, 0, len(usage))
	for key, configs := range usage {
		if len(configs) > 1 {
			keys = append(keys, key)
		}
	}
	sort.Strings(keys)

	var out []SharedMember
	for _, key := range keys {
		configs := uniqueHex(usage[key])
		out = append(out, SharedMember{
			MemberDigest: mustHex(key),
			ObjectID:     objects[key],
			UsedByConfig: configs,
		})
	}
	return out
}

func uniqueHex(in []Hex) []Hex {
	seen := map[string]bool{}
	var out []Hex
	for _, item := range in {
		key := hexKey(item)
		if !seen[key] {
			seen[key] = true
			out = append(out, append(Hex(nil), item...))
		}
	}
	sort.Slice(out, func(i, j int) bool { return hexKey(out[i]) < hexKey(out[j]) })
	return out
}

func mustHex(value string) Hex {
	decoded, err := decodeHex(value)
	if err != nil {
		panic(err)
	}
	return decoded
}
