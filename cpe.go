package sbomguard

import (
	"fmt"
	"strings"
	"unicode"
)

type cpeParts struct {
	Raw       string
	Part      string
	Vendor    string
	Product   string
	Version   string
	Update    string
	Edition   string
	Language  string
	SWEdition string
	TargetSW  string
	TargetHW  string
	Other     string
}

type cpeIssue struct {
	Code     string
	Path     string
	Message  string
	Evidence string
}

func validateCPE(raw, path, componentID string, policy effectivePolicy, report *Report) (cpeParts, bool) {
	parts, issues := parseCPE23(raw)
	if len(issues) == 0 {
		if len(policy.cpeVendors) > 0 && !policy.cpeVendors[strings.ToLower(parts.Vendor)] {
			issues = append(issues, cpeIssue{
				Code: CodeCPEPolicyDenied, Path: "vendor",
				Message:  fmt.Sprintf("CPE vendor %q is not allowed by policy", parts.Vendor),
				Evidence: parts.Vendor,
			})
		}
		if len(policy.cpeProducts) > 0 && !policy.cpeProducts[strings.ToLower(parts.Product)] {
			issues = append(issues, cpeIssue{
				Code: CodeCPEPolicyDenied, Path: "product",
				Message:  fmt.Sprintf("CPE product %q is not allowed by policy", parts.Product),
				Evidence: parts.Product,
			})
		}
	}
	for _, issue := range issues {
		issuePath := path
		if issue.Path != "" {
			issuePath += "/" + issue.Path
		}
		addFinding(report, issue.Code, SeverityError, issuePath, componentID, issue.Message, issue.Evidence)
	}
	return parts, len(issues) == 0
}

func parseCPE23(raw string) (cpeParts, []cpeIssue) {
	var parts cpeParts
	parts.Raw = raw
	if raw == "" {
		return parts, []cpeIssue{{Code: CodeCPEInvalid, Message: "CPE is empty"}}
	}
	if !strings.HasPrefix(raw, "cpe:2.3:") {
		return parts, []cpeIssue{{
			Code:    CodeCPEInvalid,
			Message: "CPE must use the CPE 2.3 formatted-string prefix cpe:2.3:",
		}}
	}
	body := strings.TrimPrefix(raw, "cpe:2.3:")
	fields, splitIssue := splitCPEFields(body)
	if splitIssue != nil {
		return parts, []cpeIssue{*splitIssue}
	}
	if len(fields) != 11 {
		code := CodeCPEInvalid
		message := fmt.Sprintf("CPE 2.3 requires 11 attributes after cpe:2.3, got %d", len(fields))
		if len(fields) > 11 {
			code = CodeCPEUnescapedColon
			message = "CPE 2.3 contains an unescaped colon in an attribute"
		}
		return parts, []cpeIssue{{Code: code, Message: message, Evidence: raw}}
	}
	allWildcards := true
	for _, field := range fields {
		if field != "*" {
			allWildcards = false
			break
		}
	}
	if allWildcards {
		return parts, []cpeIssue{{
			Code:     CodeCPEAllWildcards,
			Message:  "CPE consists entirely of wildcard attributes and cannot identify a component",
			Evidence: raw,
		}}
	}

	values := make([]string, len(fields))
	var issues []cpeIssue
	for index, field := range fields {
		value, issue := decodeCPEField(field, index)
		if issue != nil {
			issues = append(issues, *issue)
			continue
		}
		values[index] = value
	}
	if len(issues) > 0 {
		return parts, issues
	}

	parts.Part = values[0]
	parts.Vendor = values[1]
	parts.Product = values[2]
	parts.Version = values[3]
	parts.Update = values[4]
	parts.Edition = values[5]
	parts.Language = values[6]
	parts.SWEdition = values[7]
	parts.TargetSW = values[8]
	parts.TargetHW = values[9]
	parts.Other = values[10]

	if parts.Part != "a" && parts.Part != "o" && parts.Part != "h" {
		issues = append(issues, cpeIssue{
			Code: CodeCPEInvalid, Path: "part",
			Message:  "CPE part must be a (application), o (operating system) or h (hardware)",
			Evidence: parts.Part,
		})
	}
	if parts.Vendor == "*" || parts.Product == "*" {
		issues = append(issues, cpeIssue{
			Code: CodeCPEWildcard, Path: "vendor,product",
			Message:  "CPE vendor/product must be concrete; wildcarding either makes CVE matching indiscriminate",
			Evidence: raw,
		})
	}
	return parts, issues
}

func splitCPEFields(body string) ([]string, *cpeIssue) {
	var fields []string
	var current strings.Builder
	escaped := false
	for _, r := range body {
		switch {
		case escaped:
			current.WriteRune(r)
			escaped = false
		case r == '\\':
			current.WriteRune(r)
			escaped = true
		case r == ':':
			fields = append(fields, current.String())
			current.Reset()
		default:
			current.WriteRune(r)
		}
	}
	if escaped {
		return nil, &cpeIssue{Code: CodeCPEInvalid, Message: "CPE ends with a dangling escape character"}
	}
	fields = append(fields, current.String())
	return fields, nil
}

func decodeCPEField(raw string, index int) (string, *cpeIssue) {
	location := fmt.Sprintf("attribute[%d]", index)
	if raw == "" {
		return "", &cpeIssue{Code: CodeCPEInvalid, Path: location, Message: "CPE attribute is empty"}
	}
	if raw == "*" || raw == "-" {
		return raw, nil
	}
	if strings.Contains(raw, "?") {
		return "", &cpeIssue{
			Code: CodeCPEInvalid, Path: location,
			Message:  "CPE '?' is not a valid formatted-string escape or wildcard",
			Evidence: raw,
		}
	}
	if hasUnescapedStar(raw) {
		return "", &cpeIssue{
			Code: CodeCPEWildcard, Path: location,
			Message:  "CPE wildcard must occupy the entire attribute",
			Evidence: raw,
		}
	}

	var out strings.Builder
	escaped := false
	for _, r := range raw {
		if escaped {
			out.WriteRune(r)
			escaped = false
			continue
		}
		if r == '\\' {
			escaped = true
			continue
		}
		out.WriteRune(r)
	}
	if escaped {
		return "", &cpeIssue{Code: CodeCPEInvalid, Path: location, Message: "CPE attribute ends with a dangling escape"}
	}
	value := out.String()
	if value == "" {
		return "", &cpeIssue{Code: CodeCPEInvalid, Path: location, Message: "CPE attribute decodes to an empty value"}
	}
	for _, r := range value {
		if isBidiControl(r) || unicode.IsControl(r) {
			return "", &cpeIssue{
				Code: CodeCPEInvalid, Path: location,
				Message:  "CPE attribute contains a control character",
				Evidence: fmt.Sprintf("U+%04X", r),
			}
		}
	}
	return value, nil
}

func hasUnescapedStar(raw string) bool {
	escaped := false
	for _, r := range raw {
		if escaped {
			escaped = false
			continue
		}
		if r == '\\' {
			escaped = true
			continue
		}
		if r == '*' {
			return true
		}
	}
	return false
}

func checkPURLCPEConflict(componentID, purlPath string, purl purlParts, purlRaw string, cpe cpeParts, report *Report) {
	if cpe.Product == "*" || cpe.Product == "-" {
		return
	}
	if normalizeCPEIdentifier(purl.Product) != normalizeCPEIdentifier(cpe.Product) {
		addFinding(report, CodePURLCPEConflict, SeverityError, purlPath, componentID,
			"PURL name/product conflicts with CPE product",
			fmt.Sprintf("purl=%q cpe_vendor=%q cpe_product=%q", purlRaw, cpe.Vendor, cpe.Product))
		return
	}
	if cpe.Vendor == "*" || cpe.Vendor == "-" || purl.Namespace == "" {
		return
	}
	candidates := purlVendorCandidates(purl)
	if len(candidates) == 0 {
		return
	}
	cpeVendor := normalizeCPEIdentifier(cpe.Vendor)
	for _, candidate := range candidates {
		if normalizeCPEIdentifier(candidate) == cpeVendor {
			return
		}
	}
	addFinding(report, CodePURLCPEConflict, SeverityError, purlPath, componentID,
		"PURL namespace/vendor conflicts with CPE vendor",
		fmt.Sprintf("purl=%q cpe_vendor=%q cpe_product=%q", purlRaw, cpe.Vendor, cpe.Product))
}

func purlVendorCandidates(parts purlParts) []string {
	if parts.Namespace == "" {
		return nil
	}
	namespaces := strings.Split(parts.Namespace, "/")
	last := strings.TrimPrefix(namespaces[len(namespaces)-1], "@")
	candidates := []string{last}
	pieces := strings.Split(last, ".")
	if len(pieces) > 1 {
		for i := 1; i < len(pieces); i++ {
			candidates = append(candidates, pieces[i])
			if i+1 < len(pieces) {
				candidates = append(candidates, strings.Join(pieces[i:], "."))
			}
		}
	}
	if strings.HasPrefix(last, "@") {
		candidates = append(candidates, strings.TrimPrefix(last, "@"))
	}
	seen := make(map[string]bool)
	var unique []string
	for _, candidate := range candidates {
		candidate = strings.TrimSpace(candidate)
		if candidate == "" || seen[candidate] {
			continue
		}
		seen[candidate] = true
		unique = append(unique, candidate)
	}
	return unique
}

func normalizeCPEIdentifier(value string) string {
	value = strings.ToLower(strings.TrimSpace(value))
	replacer := strings.NewReplacer("-", "", "_", "", " ", "", ".", "")
	return replacer.Replace(value)
}
