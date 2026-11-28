package mailauth

import (
	"fmt"
	"strconv"
	"strings"
)

// DMARCPolicy is the published disposition for failed authentication.
type DMARCPolicy string

const (
	DMARCPolicyNone       DMARCPolicy = "none"
	DMARCPolicyQuarantine DMARCPolicy = "quarantine"
	DMARCPolicyReject     DMARCPolicy = "reject"
)

// PolicyAction is the final gateway action. Pass is distinct from the DMARC
// p=none disposition.
type PolicyAction string

const (
	ActionPass       PolicyAction = "pass"
	ActionNone       PolicyAction = "none"
	ActionQuarantine PolicyAction = "quarantine"
	ActionReject     PolicyAction = "reject"
)

// AlignmentMode selects strict (s) or relaxed (r) identifier alignment.
type AlignmentMode string

const (
	AlignmentRelaxed AlignmentMode = "r"
	AlignmentStrict  AlignmentMode = "s"
)

// SPF outcomes used by DMARC.
const (
	SPFPass      = "pass"
	SPFFail      = "fail"
	SPFSoftFail  = "softfail"
	SPFNeutral   = "neutral"
	SPFTempError = "temperror"
	SPFPermError = "permerror"
	SPFNone      = "none"
)

// SPFResult is the already-resolved SPF authentication result supplied by the
// caller. MailFromDomain may be a bare domain or a full MAIL FROM address;
// Domain is accepted as an alias.
type SPFResult struct {
	MailFromDomain string `json:"mailfrom_domain,omitempty"`
	MailFrom       string `json:"mailfrom,omitempty"`
	Domain         string `json:"domain,omitempty"`
	Result         string `json:"result"`
}

// DMARCRecord is a parsed v=DMARC1 policy record.
type DMARCRecord struct {
	Version         string            `json:"version"`
	Policy          DMARCPolicy       `json:"policy"`
	SubdomainPolicy DMARCPolicy       `json:"subdomain_policy,omitempty"`
	DKIMAlignment   AlignmentMode     `json:"adkim"`
	SPFAlignment    AlignmentMode     `json:"aspf"`
	Tags            map[string]string `json:"tags,omitempty"`
	Raw             string            `json:"-"`
}

// DMARCError reports a malformed or unsupported DMARC record.
type DMARCError struct {
	Code    string
	Message string
}

func (e *DMARCError) Error() string {
	return fmt.Sprintf("%s: %s", e.Code, e.Message)
}

// ParseDMARCRecord parses v=DMARC1; p=; sp=; adkim=; aspf= policy tags.
// Duplicate tags and missing mandatory tags are rejected.
func ParseDMARCRecord(raw string) (*DMARCRecord, error) {
	raw = strings.TrimSpace(raw)
	if raw == "" {
		return nil, &DMARCError{Code: CodeDMARCParseError, Message: "empty DMARC record"}
	}
	tags := make(map[string]string)
	order := make([]string, 0, 8)
	segments := strings.Split(raw, ";")
	for i, rawSegment := range segments {
		segment := strings.TrimSpace(rawSegment)
		if segment == "" {
			if i == len(segments)-1 {
				continue
			}
			return nil, &DMARCError{Code: CodeDMARCParseError, Message: "empty DMARC tag segment"}
		}
		eq := strings.IndexByte(segment, '=')
		if eq <= 0 {
			return nil, &DMARCError{
				Code:    CodeDMARCParseError,
				Message: fmt.Sprintf("malformed DMARC tag %q", segment),
			}
		}
		name := strings.ToLower(strings.TrimSpace(segment[:eq]))
		if !validTagName(name) {
			return nil, &DMARCError{
				Code:    CodeDMARCParseError,
				Message: fmt.Sprintf("invalid DMARC tag name %q", name),
			}
		}
		if _, exists := tags[name]; exists {
			return nil, &DMARCError{
				Code:    CodeDMARCParseError,
				Message: fmt.Sprintf("duplicate DMARC tag %s=", name),
			}
		}
		tags[name] = strings.TrimSpace(segment[eq+1:])
		order = append(order, name)
	}

	if len(order) == 0 || order[0] != "v" {
		return nil, &DMARCError{
			Code:    CodeDMARCParseError,
			Message: "v= must be the first DMARC tag",
		}
	}
	if tags["v"] != "DMARC1" {
		return nil, &DMARCError{
			Code:    CodeDMARCParseError,
			Message: "only v=DMARC1 is supported",
		}
	}
	if _, ok := tags["p"]; !ok {
		return nil, &DMARCError{
			Code:    CodeDMARCParseError,
			Message: "mandatory p= tag is missing",
		}
	}

	policy, err := parseDMARCPolicy("p", tags["p"])
	if err != nil {
		return nil, err
	}
	subdomain := DMARCPolicy("")
	if rawSubdomain, ok := tags["sp"]; ok {
		subdomain, err = parseDMARCPolicy("sp", rawSubdomain)
		if err != nil {
			return nil, err
		}
	}

	adkim, err := parseAlignmentTag("adkim", tags, AlignmentRelaxed)
	if err != nil {
		return nil, err
	}
	aspf, err := parseAlignmentTag("aspf", tags, AlignmentRelaxed)
	if err != nil {
		return nil, err
	}

	return &DMARCRecord{
		Version:         "DMARC1",
		Policy:          policy,
		SubdomainPolicy: subdomain,
		DKIMAlignment:   adkim,
		SPFAlignment:    aspf,
		Tags:            tags,
		Raw:             raw,
	}, nil
}

func parseDMARCPolicy(tag, value string) (DMARCPolicy, error) {
	switch DMARCPolicy(strings.ToLower(strings.TrimSpace(value))) {
	case DMARCPolicyNone, DMARCPolicyQuarantine, DMARCPolicyReject:
		return DMARCPolicy(strings.ToLower(strings.TrimSpace(value))), nil
	default:
		return "", &DMARCError{
			Code:    CodeDMARCParseError,
			Message: fmt.Sprintf("%s= must be none, quarantine, or reject", tag),
		}
	}
}

func parseAlignmentTag(tag string, tags map[string]string, fallback AlignmentMode) (AlignmentMode, error) {
	value, ok := tags[tag]
	if !ok {
		return fallback, nil
	}
	value = strings.ToLower(strings.TrimSpace(value))
	switch AlignmentMode(value) {
	case AlignmentRelaxed, AlignmentStrict:
		return AlignmentMode(value), nil
	default:
		return "", &DMARCError{
			Code:    CodeDMARCParseError,
			Message: tag + "= must be r (relaxed) or s (strict)",
		}
	}
}

// PolicyFor returns the policy that applies to a From domain. sp= overrides
// p= for a subdomain of the organizational domain.
func (r *DMARCRecord) PolicyFor(fromDomain string) DMARCPolicy {
	if r == nil {
		return DMARCPolicyNone
	}
	normalized := NormalizeDomain(fromDomain)
	if normalized == "" {
		return r.Policy
	}
	org := OrganizationalDomain(normalized)
	if org != "" && normalized != org && r.SubdomainPolicy != "" {
		return r.SubdomainPolicy
	}
	return r.Policy
}

// DomainsAligned applies DMARC strict or relaxed identifier alignment.
func DomainsAligned(identifierDomain, authenticatedDomain string, mode AlignmentMode) bool {
	identifier := NormalizeDomain(identifierDomain)
	authenticated := NormalizeDomain(authenticatedDomain)
	if identifier == "" || authenticated == "" {
		return false
	}
	switch mode {
	case AlignmentStrict:
		return identifier == authenticated
	default: // relaxed is the DMARC default
		identifierOrg := OrganizationalDomain(identifier)
		authenticatedOrg := OrganizationalDomain(authenticated)
		return identifierOrg != "" && identifierOrg == authenticatedOrg
	}
}

// DMARCInput feeds one policy evaluation.
type DMARCInput struct {
	FromDomain string
	Record     *DMARCRecord
	SPF        SPFResult
	DKIM       []*DKIMResult
}

// DMARCEvaluation is the detailed alignment and disposition result.
type DMARCEvaluation struct {
	FromDomain           string       `json:"from_domain"`
	OrganizationalDomain string       `json:"organizational_domain,omitempty"`
	Record               *DMARCRecord `json:"record,omitempty"`
	EffectivePolicy      DMARCPolicy  `json:"effective_policy"`
	SPFAligned           bool         `json:"spf_aligned"`
	DKIMAligned          bool         `json:"dkim_aligned"`
	Authenticated        bool         `json:"authenticated"`
	Action               PolicyAction `json:"action"`
	Findings             []Finding    `json:"findings,omitempty"`
}

// EvaluateDMARC combines caller-supplied SPF and DKIM verification results.
func EvaluateDMARC(input DMARCInput) *DMARCEvaluation {
	evaluation := &DMARCEvaluation{
		FromDomain:           NormalizeDomain(input.FromDomain),
		OrganizationalDomain: OrganizationalDomain(input.FromDomain),
		Record:               input.Record,
		EffectivePolicy:      DMARCPolicyNone,
		Action:               ActionNone,
	}
	if evaluation.FromDomain == "" {
		evaluation.Findings = append(evaluation.Findings, finding(
			CodeInvalidDMARCDomain, SeverityCritical, -1, "From",
			"From domain cannot be normalized for DMARC alignment",
		))
		return evaluation
	}

	if input.Record == nil {
		evaluation.Findings = append(evaluation.Findings, finding(
			CodeDMARCRecordMissing, SeverityWarning, -1, "",
			"no DMARC record was supplied; no enforcing policy is available",
		))
	} else {
		evaluation.EffectivePolicy = input.Record.PolicyFor(evaluation.FromDomain)
	}

	spfMode := AlignmentRelaxed
	dkimMode := AlignmentRelaxed
	if input.Record != nil {
		spfMode = input.Record.SPFAlignment
		dkimMode = input.Record.DKIMAlignment
	}

	spfDomain := normalizeSPFDomain(input.SPF)
	if strings.EqualFold(strings.TrimSpace(input.SPF.Result), SPFPass) &&
		DomainsAligned(evaluation.FromDomain, spfDomain, spfMode) {
		evaluation.SPFAligned = true
		evaluation.Findings = append(evaluation.Findings, finding(
			CodeDMARCSPFAligned, SeverityInfo, -1, "",
			fmt.Sprintf("SPF pass for %s aligns with From domain %s", spfDomain, evaluation.FromDomain),
		))
	}

	for _, dkim := range input.DKIM {
		if dkim == nil || !dkim.Pass || len(dkim.AttackCodes) > 0 {
			continue
		}
		dkimDomain := dkim.Domain
		if dkimDomain == "" && dkim.Signature != nil {
			dkimDomain = dkim.Signature.Domain
		}
		if DomainsAligned(evaluation.FromDomain, dkimDomain, dkimMode) {
			evaluation.DKIMAligned = true
			evaluation.Findings = append(evaluation.Findings, finding(
				CodeDMARCDKIMAligned, SeverityInfo, dkim.SignatureIndex, "DKIM-Signature",
				fmt.Sprintf("verified DKIM domain %s aligns with From domain %s", dkimDomain, evaluation.FromDomain),
			))
			break
		}
	}

	evaluation.Authenticated = evaluation.SPFAligned || evaluation.DKIMAligned
	if input.Record == nil {
		// RFC 7489: without a published record there is no DMARC policy to
		// apply. Authentication can still be recorded, but the disposition is
		// none rather than pass.
		evaluation.Action = ActionNone
		if !evaluation.Authenticated {
			evaluation.Findings = append(evaluation.Findings, finding(
				CodeDMARCNoAlignment, SeverityWarning, -1, "",
				"neither SPF nor DKIM produced an aligned pass",
			))
		}
		return evaluation
	}
	if evaluation.Authenticated {
		evaluation.Action = ActionPass
		evaluation.Findings = append(evaluation.Findings, finding(
			CodeDMARCPass, SeverityInfo, -1, "",
			"at least one authenticated identifier aligns with the From domain",
		))
		return evaluation
	}

	evaluation.Action = actionForPolicy(evaluation.EffectivePolicy)
	evaluation.Findings = append(evaluation.Findings, finding(
		CodeDMARCNoAlignment, SeverityWarning, -1, "",
		"neither SPF nor DKIM produced an aligned pass",
	))
	evaluation.Findings = append(evaluation.Findings, finding(
		CodeDMARCPolicyApplied, SeverityInfo, -1, "",
		fmt.Sprintf("DMARC policy %s applies to %s", evaluation.EffectivePolicy, evaluation.FromDomain),
	))
	return evaluation
}

// EvaluateDMARCResult is a positional convenience wrapper.
func EvaluateDMARCResult(
	fromDomain string,
	record *DMARCRecord,
	spf SPFResult,
	dkim []*DKIMResult,
) *DMARCEvaluation {
	return EvaluateDMARC(DMARCInput{
		FromDomain: fromDomain,
		Record:     record,
		SPF:        spf,
		DKIM:       dkim,
	})
}

func actionForPolicy(policy DMARCPolicy) PolicyAction {
	switch policy {
	case DMARCPolicyReject:
		return ActionReject
	case DMARCPolicyQuarantine:
		return ActionQuarantine
	default:
		return ActionNone
	}
}

func normalizeSPFDomain(spf SPFResult) string {
	domain := strings.TrimSpace(spf.MailFromDomain)
	if domain == "" {
		domain = strings.TrimSpace(spf.MailFrom)
	}
	if domain == "" {
		domain = strings.TrimSpace(spf.Domain)
	}
	if at := strings.LastIndexByte(domain, '@'); at >= 0 {
		domain = domain[at+1:]
	}
	return NormalizeDomain(domain)
}

// ParseReportedDMARCPct is retained for policy telemetry; pct is not used to
// alter deterministic authentication results because sampling is deployment
// policy, not a signature primitive.
func ParseReportedDMARCPct(record *DMARCRecord) int {
	if record == nil {
		return 100
	}
	value, ok := record.Tags["pct"]
	if !ok {
		return 100
	}
	pct, err := strconv.Atoi(strings.TrimSpace(value))
	if err != nil || pct < 0 || pct > 100 {
		return 100
	}
	return pct
}
