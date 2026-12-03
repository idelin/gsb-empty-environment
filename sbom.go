// Package sbomguard provides strict, dependency-free validation for SPDX 2.3
// and CycloneDX 1.5 JSON SBOMs.
package sbomguard

import (
	"bytes"
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// Severity classifies a finding. Only error findings make a report invalid.
type Severity string

const (
	SeverityError   Severity = "error"
	SeverityWarning Severity = "warning"
)

// Finding codes are stable identifiers suitable for gateway policy rules.
const (
	CodeJSONSyntax              = "JSON_SYNTAX"
	CodeJSONTrailingData        = "JSON_TRAILING_DATA"
	CodeJSONDuplicateKey        = "JSON_DUPLICATE_KEY"
	CodeJSONDepthExceeded       = "JSON_DEPTH_EXCEEDED"
	CodeJSONBidiControl         = "JSON_BIDI_CONTROL"
	CodeUnsupportedFormat       = "SBOM_UNSUPPORTED_FORMAT"
	CodeUnsupportedSpecVersion  = "SBOM_UNSUPPORTED_SPEC_VERSION"
	CodeMalformedDocument       = "SBOM_MALFORMED_DOCUMENT"
	CodeTooManyComponents       = "SBOM_TOO_MANY_COMPONENTS"
	CodeDuplicateComponentID    = "SBOM_DUPLICATE_COMPONENT_ID"
	CodeMissingComponentID      = "SBOM_MISSING_COMPONENT_ID"
	CodeDanglingEdge            = "GRAPH_DANGLING_EDGE"
	CodeDependencyCycle         = "GRAPH_DEPENDENCY_CYCLE"
	CodeOrphanComponent         = "GRAPH_ORPHAN_COMPONENT"
	CodeRootDeclarationInvalid  = "GRAPH_ROOT_DECLARATION_INVALID"
	CodeRootDeclarationMismatch = "GRAPH_ROOT_DECLARATION_MISMATCH"
	CodeRootMissing             = "GRAPH_ROOT_MISSING"
	CodePURLInvalid             = "PURL_INVALID"
	CodePURLType                = "PURL_INVALID_TYPE"
	CodePURLInvalidType         = CodePURLType
	CodePURLEncodedUnreserved   = "PURL_ENCODED_UNRESERVED"
	CodePURLEncodedSeparator    = "PURL_ENCODED_SEPARATOR"
	CodePURLTraversal           = "PURL_SUBPATH_TRAVERSAL"
	CodePURLDuplicateQualifier  = "PURL_DUPLICATE_QUALIFIER"
	CodeCPEInvalid              = "CPE_INVALID"
	CodeCPEUnescapedColon       = "CPE_UNESCAPED_COLON"
	CodeCPEWildcard             = "CPE_WILDCARD_ABUSE"
	CodeCPEAllWildcards         = "CPE_ALL_WILDCARDS"
	CodeCPEPolicyDenied         = "CPE_POLICY_DENIED"
	CodePURLCPEConflict         = "PURL_CPE_CONFLICT"
	CodeHashAlgorithm           = "HASH_UNSUPPORTED_ALGORITHM"
	CodeHashWeak                = "HASH_WEAK_ALGORITHM"
	CodeHashLength              = "HASH_LENGTH_MISMATCH"
	CodeHashHex                 = "HASH_INVALID_HEX"
	CodeHashAllZero             = "HASH_ALL_ZERO"
	CodeHashMalformed           = "HASH_MALFORMED"
	CodeLicenseInvalid          = "LICENSE_EXPRESSION_INVALID"
	CodeLicenseDenied           = "LICENSE_NOT_ALLOWED"
)

// Format values returned in Report.Format.
const (
	FormatSPDX      = "spdx"
	FormatCycloneDX = "cyclonedx"
)

// Policy controls the strictness of the validation. The zero value is usable:
// it enables all structural and graph checks, a 64-level JSON depth limit,
// known PURL types, and strong checksum algorithms.
//
// AllowedLicenses is an SPDX identifier allow-list. When it is empty, license
// expressions are syntax-checked but identifiers are not policy-filtered.
// AllowedPURLTypes and AllowedHashAlgorithms replace the built-in safe
// defaults when non-empty. CPE vendor/product allow-lists are enforced only
// when configured.
type Policy struct {
	MaxDepth              int
	MaxJSONDepth          int
	MaxComponents         int
	AllowedPURLTypes      []string
	AllowedLicenses       []string
	AllowedHashAlgorithms []string
	AllowedCPEVendors     []string
	AllowedCPEProducts    []string
	AllowWeakHashes       bool
}

// DefaultPolicy returns the recommended gateway defaults.
func DefaultPolicy() Policy {
	return Policy{
		MaxDepth:      64,
		MaxComponents: 10000,
	}
}

// Finding is one security or integrity violation. Path is a JSON Pointer-like
// location (for example /components/0/purl), and Component is the affected
// component identifier when one is known.
type Finding struct {
	Code      string   `json:"code"`
	Severity  Severity `json:"severity"`
	Path      string   `json:"path,omitempty"`
	Component string   `json:"component,omitempty"`
	Message   string   `json:"message"`
	Evidence  string   `json:"evidence,omitempty"`
}

// Error implements error for callers that prefer to surface a finding.
func (f Finding) Error() string {
	if f.Path != "" {
		return fmt.Sprintf("%s at %s: %s", f.Code, f.Path, f.Message)
	}
	return fmt.Sprintf("%s: %s", f.Code, f.Message)
}

// Report is the deterministic result of InspectSBOM.
type Report struct {
	Valid      bool      `json:"valid"`
	Format     string    `json:"format,omitempty"`
	Findings   []Finding `json:"findings"`
	Components int       `json:"components"`
	Edges      int       `json:"edges"`
	Roots      []string  `json:"roots,omitempty"`
}

// IsValid is an alias for the Valid field.
func (r Report) IsValid() bool { return r.Valid }

// HasErrors reports whether any finding has error severity.
func (r Report) HasErrors() bool {
	for _, f := range r.Findings {
		if f.Severity == SeverityError {
			return true
		}
	}
	return false
}

// FindingsByCode returns findings matching code.
func (r Report) FindingsByCode(code string) []Finding {
	var out []Finding
	for _, f := range r.Findings {
		if f.Code == code {
			out = append(out, f)
		}
	}
	return out
}

// InspectSBOM validates raw SBOM bytes. If more than one Policy is supplied,
// the first one is used. It never panics and never returns an inconclusive
// result: malformed input is represented as findings.
func InspectSBOM(data []byte, policies ...Policy) Report {
	policy := DefaultPolicy()
	if len(policies) > 0 {
		policy = policies[0]
	}
	ep := normalizePolicy(policy)
	report := Report{Findings: make([]Finding, 0), Valid: false}

	if len(data) == 0 {
		report.Findings = append(report.Findings, Finding{
			Code: CodeJSONSyntax, Severity: SeverityError,
			Message: "empty SBOM document",
		})
		return finishReport(report)
	}

	report.Findings = append(report.Findings, preflightJSON(data, ep.maxDepth)...)
	if hasError(report.Findings) {
		return finishReport(report)
	}

	raw, err := decodeJSONObject(data)
	if err != nil {
		if err != nil && strings.Contains(err.Error(), "not a JSON object") {
			report.Findings = append(report.Findings, Finding{
				Code: CodeUnsupportedFormat, Severity: SeverityError,
				Message: err.Error(),
			})
		} else {
			report.Findings = append(report.Findings, Finding{
				Code: CodeJSONSyntax, Severity: SeverityError,
				Message: err.Error(),
			})
		}
		return finishReport(report)
	}

	format, ok := detectFormat(raw, &report)
	if !ok {
		return finishReport(report)
	}
	report.Format = format

	switch format {
	case FormatSPDX:
		inspectSPDX(raw, ep, &report)
	case FormatCycloneDX:
		inspectCycloneDX(raw, ep, &report)
	default:
		report.Findings = append(report.Findings, Finding{
			Code: CodeUnsupportedFormat, Severity: SeverityError,
			Message: "unrecognized SBOM format",
		})
	}

	return finishReport(report)
}

func finishReport(report Report) Report {
	sort.SliceStable(report.Findings, func(i, j int) bool {
		if report.Findings[i].Severity != report.Findings[j].Severity {
			return report.Findings[i].Severity == SeverityError
		}
		if report.Findings[i].Code != report.Findings[j].Code {
			return report.Findings[i].Code < report.Findings[j].Code
		}
		return report.Findings[i].Path < report.Findings[j].Path
	})
	report.Valid = !hasError(report.Findings)
	if report.Findings == nil {
		report.Findings = make([]Finding, 0)
	}
	sort.Strings(report.Roots)
	return report
}

func hasError(findings []Finding) bool {
	for _, f := range findings {
		if f.Severity == SeverityError {
			return true
		}
	}
	return false
}

func addFinding(report *Report, code string, severity Severity, path, component, message, evidence string) {
	report.Findings = append(report.Findings, Finding{
		Code: code, Severity: severity, Path: path,
		Component: component, Message: message, Evidence: evidence,
	})
}

func decodeJSONObject(data []byte) (map[string]any, error) {
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.UseNumber()
	var value any
	if err := dec.Decode(&value); err != nil {
		return nil, err
	}
	obj, ok := value.(map[string]any)
	if !ok {
		return nil, fmt.Errorf("not a JSON object")
	}
	return obj, nil
}

type effectivePolicy struct {
	maxDepth        int
	maxComponents   int
	purlTypes       map[string]bool
	licenses        map[string]bool
	hashAlgorithms  map[string]bool
	cpeVendors      map[string]bool
	cpeProducts     map[string]bool
	allowWeakHashes bool
}

func normalizePolicy(p Policy) effectivePolicy {
	depth := p.MaxDepth
	if p.MaxJSONDepth > 0 {
		depth = p.MaxJSONDepth
	}
	if depth <= 0 {
		depth = 64
	}
	maxComponents := p.MaxComponents
	if maxComponents <= 0 {
		maxComponents = 10000
	}
	ep := effectivePolicy{
		maxDepth: depth, maxComponents: maxComponents, allowWeakHashes: p.AllowWeakHashes,
		purlTypes: make(map[string]bool), licenses: make(map[string]bool),
		hashAlgorithms: make(map[string]bool), cpeVendors: make(map[string]bool),
		cpeProducts: make(map[string]bool),
	}
	if len(p.AllowedPURLTypes) == 0 {
		for _, t := range defaultPURLTypes {
			ep.purlTypes[t] = true
		}
	} else {
		for _, t := range p.AllowedPURLTypes {
			ep.purlTypes[strings.ToLower(strings.TrimSpace(t))] = true
		}
	}
	for _, l := range p.AllowedLicenses {
		ep.licenses[l] = true
	}
	if len(p.AllowedHashAlgorithms) == 0 {
		for _, a := range defaultHashAlgorithms {
			ep.hashAlgorithms[a] = true
		}
	} else {
		for _, a := range p.AllowedHashAlgorithms {
			ep.hashAlgorithms[normalizeHashAlgorithm(a)] = true
		}
	}
	if ep.allowWeakHashes {
		for _, weak := range []string{"md5", "sha1", "adler32", "crc32"} {
			ep.hashAlgorithms[weak] = true
		}
	}
	for _, v := range p.AllowedCPEVendors {
		ep.cpeVendors[strings.ToLower(v)] = true
	}
	for _, v := range p.AllowedCPEProducts {
		ep.cpeProducts[strings.ToLower(v)] = true
	}
	return ep
}

var defaultPURLTypes = []string{
	"alpm", "apk", "bitbucket", "bitnami", "brew", "cargo", "cocoapods",
	"composer", "conan", "conda", "cpan", "cran", "deb", "deno", "docker",
	"elm", "gem", "generic", "github", "gitlab", "golang", "hackage", "hex",
	"huggingface", "luarocks", "maven", "mlflow", "npm", "nuget", "oci",
	"opam", "pear", "php", "pub", "pypi", "qpkg", "rpm", "swift", "swid",
	"terraform", "vcpkg", "wordpress",
}

var defaultHashAlgorithms = []string{
	"sha224", "sha256", "sha384", "sha512", "sha3224", "sha3256",
	"sha3384", "sha3512", "blake2b256", "blake2b384", "blake2b512",
	"blake3", "sha512224", "sha512256",
}
