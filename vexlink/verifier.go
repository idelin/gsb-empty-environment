package vexlink

import (
	"encoding/json"
	"fmt"
)

// VerificationReport is the independent acceptor result.
type VerificationReport struct {
	Accepted bool     `json:"accepted"`
	Verdict  string   `json:"verdict"`
	Checks   []Check  `json:"checks"`
	Errors   []string `json:"errors"`
}

// Check is one explicitly re-run acceptance invariant.
type Check struct {
	Name   string `json:"name"`
	Passed bool   `json:"passed"`
	Detail string `json:"detail,omitempty"`
}

// VerifyCertificate is the standalone acceptance entry point. It trusts no
// precomputed result: every signature is re-checked and the entire extraction
// closure, binding enumeration and reachability analysis is recomputed.
func VerifyCertificate(certEnv Envelope, in *Evidence) (*VerificationReport, error) {
	report := &VerificationReport{}
	addCheck := func(name string, passed bool, detail string) {
		report.Checks = append(report.Checks, Check{Name: name, Passed: passed, Detail: detail})
		if !passed {
			report.Errors = append(report.Errors, fmt.Sprintf("%s: %s", name, detail))
		}
	}

	var cert Certificate
	if err := VerifyEnvelope(certEnv, in.Trust.VEXKeys, &cert); err != nil {
		return nil, fmt.Errorf("certificate signature: %w", err)
	}
	if certEnv.ContentType != TypeCertificate {
		return nil, fmt.Errorf("certificate has content type %q", certEnv.ContentType)
	}
	addCheck("certificate_signature", true, "VEX certificate signature verifies")

	bundle, err := LoadEvidence(in)
	if err != nil {
		return nil, fmt.Errorf("evidence load: %w", err)
	}
	addCheck("signed_evidence", len(bundle.gaps) == 0,
		fmt.Sprintf("%d evidence gap(s) during signature verification", len(bundle.gaps)))
	for _, gap := range bundle.gaps {
		report.Errors = append(report.Errors, gap)
	}

	expected := recomputeCertificate(bundle)

	addCheck("condition_consistency",
		equalJSON(cert.ConfigResults, expected.ConfigResults, func(r ConfigResult) any {
			return r.ConditionTrace
		}),
		"every conditional reference matches build-tag evaluation")

	addCheck("extraction_closure",
		equalJSON(cert.ConfigResults, expected.ConfigResults, func(r ConfigResult) any {
			return struct {
				Steps   []ExtractionStep `json:"steps"`
				Objects []ObjectID       `json:"objects"`
			}{r.Extraction, r.ExtractedObjects}
		}),
		"ordered group scans and fixpoint extractions reproduce exactly")

	addCheck("final_bindings",
		equalJSON(cert.ConfigResults, expected.ConfigResults, func(r ConfigResult) any {
			return r.BindingCases
		}),
		"group choose-one and all legal weak bindings reproduce exactly")

	addCheck("entry_reachability",
		equalJSON(cert.ConfigResults, expected.ConfigResults, func(r ConfigResult) any {
			reachable := map[string][]string{}
			for _, bindingCase := range r.BindingCases {
				reachable[fmt.Sprintf("case-%d", bindingCase.CaseID)] = bindingCase.ReachedObjects
			}
			return reachable
		}),
		"entry-root reachability sets and marked-object hits reproduce exactly")

	addCheck("shared_evidence",
		jsonEqual(cert.SharedMembers, expected.SharedMembers),
		"shared member digest reuse matches extracted evidence")

	addCheck("verdict_consistency",
		cert.TopVerdict == expected.TopVerdict &&
			jsonEqual(cert.ConfigResults, expected.ConfigResults),
		fmt.Sprintf("claimed %s, recomputed %s", cert.TopVerdict, expected.TopVerdict))

	report.Verdict = expected.TopVerdict
	report.Accepted = expected.TopVerdict == VerdictNotAffected && len(report.Errors) == 0
	return report, nil
}

func recomputeCertificate(bundle *verifiedBundle) *Certificate {
	cert := &Certificate{
		Schema:     TypeCertificate,
		ManifestID: bundle.link.ManifestID,
	}
	allowed := map[string]bool{}
	for _, digest := range bundle.link.AllowedDigests {
		allowed[hexKey(digest)] = true
	}
	for _, digest := range bundle.link.ConfigDigests {
		key := hexKey(digest)
		cfg, ok := bundle.configs[key]
		if !ok {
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
			panic(err)
		}
		cert.ConfigResults = append(cert.ConfigResults, *result)
	}
	cert.SharedMembers = computeSharedMembers(bundle, cert.ConfigResults)
	cert.TopVerdict, cert.Summary, cert.Reasons = aggregate(bundle, cert.ConfigResults)
	return cert
}

type configProjection struct {
	Digest     Hex `json:"digest"`
	Projection any `json:"projection"`
}

func equalJSON(got, want []ConfigResult, project func(ConfigResult) any) bool {
	if len(got) != len(want) {
		return false
	}
	for i := range got {
		if !jsonEqual(project(got[i]), project(want[i])) {
			return false
		}
	}
	return true
}

func jsonEqual(a, b any) bool {
	ca, err := CanonicalJSON(a)
	if err != nil {
		return false
	}
	cb, err := CanonicalJSON(b)
	if err != nil {
		return false
	}
	return string(ca) == string(cb)
}

// ParseCertificate decodes a certificate envelope payload without trusting it.
func ParseCertificate(env Envelope) (*Certificate, error) {
	var cert Certificate
	if err := json.Unmarshal(env.Payload, &cert); err != nil {
		return nil, err
	}
	return &cert, nil
}
