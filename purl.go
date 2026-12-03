package sbomguard

import (
	"fmt"
	"strings"
	"unicode"
	"unicode/utf8"
)

type purlParts struct {
	Type       string
	Namespace  string
	Name       string
	Version    string
	Subpath    string
	Qualifiers map[string]string
	Vendor     string
	Product    string
}

type purlIssue struct {
	Code     string
	Path     string
	Message  string
	Evidence string
}

func validatePURL(raw, path, componentID string, policy effectivePolicy, report *Report) (purlParts, bool) {
	parts, issues := parsePURL(raw, policy)
	for _, issue := range issues {
		issuePath := path
		if issue.Path != "" {
			issuePath += "/" + issue.Path
		}
		addFinding(report, issue.Code, SeverityError, issuePath, componentID, issue.Message, issue.Evidence)
	}
	return parts, len(issues) == 0
}

func parsePURL(raw string, policy effectivePolicy) (purlParts, []purlIssue) {
	var parts purlParts
	if raw == "" {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL is empty"}}
	}
	if len(raw) > 2048 {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL is unreasonably long"}}
	}
	if !strings.HasPrefix(raw, "pkg:") {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL scheme must be exactly pkg:"}}
	}
	if strings.ContainsAny(raw, " \t\r\n") {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL must not contain whitespace"}}
	}

	rest := strings.TrimPrefix(raw, "pkg:")
	rest, fragmentRaw, hasFragment, issue := splitPURLSuffix(rest, '#')
	if issue != nil {
		return parts, []purlIssue{*issue}
	}
	var queryRaw string
	var hasQuery bool
	rest, queryRaw, hasQuery, issue = splitPURLSuffix(rest, '?')
	if issue != nil {
		return parts, []purlIssue{*issue}
	}
	if hasFragment && strings.Contains(fragmentRaw, "?") {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "query delimiter appears inside the subpath"}}
	}

	slash := strings.IndexByte(rest, '/')
	if slash < 0 {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL requires a type and a name component"}}
	}
	typ := rest[:slash]
	pathRaw := rest[slash+1:]
	if typ == "" || pathRaw == "" {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL type and name must be non-empty"}}
	}
	if !validPURLTypeSyntax(typ) {
		return parts, []purlIssue{{Code: CodePURLInvalidType, Message: "PURL type must be lowercase ASCII", Evidence: typ}}
	}
	if !policy.purlTypes[typ] {
		return parts, []purlIssue{{Code: CodePURLInvalidType, Message: fmt.Sprintf("PURL type %q is not allowed", typ), Evidence: typ}}
	}
	parts.Type = typ

	rawSegments := strings.Split(pathRaw, "/")
	if len(rawSegments) < 2 {
		return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL requires a name component after the type"}}
	}
	for _, segment := range rawSegments {
		if segment == "" {
			return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL contains an empty path segment"}}
		}
	}

	last := rawSegments[len(rawSegments)-1]
	if at := strings.LastIndexByte(last, '@'); at >= 0 {
		nameRaw := last[:at]
		versionRaw := last[at+1:]
		if nameRaw == "" || versionRaw == "" {
			return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL name/version around @ must be non-empty"}}
		}
		if strings.Contains(nameRaw, "@") {
			return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL name contains an unexpected @ character"}}
		}
		last = nameRaw
		parts.Version, issue = decodePURLComponent(versionRaw, true, false, "version")
		if issue != nil {
			return parts, []purlIssue{*issue}
		}
		if parts.Version == "" {
			return parts, []purlIssue{{Code: CodePURLInvalid, Message: "PURL version is empty"}}
		}
	}

	var issues []purlIssue
	parts.Name, issue = decodePURLComponent(last, true, false, "name")
	if issue != nil {
		issues = append(issues, *issue)
	}
	if parts.Name == "" {
		issues = append(issues, purlIssue{Code: CodePURLInvalid, Message: "PURL name is empty"})
	}
	if strings.Contains(parts.Name, "@") {
		issues = append(issues, purlIssue{Code: CodePURLInvalid, Message: "decoded PURL name contains @", Evidence: parts.Name})
	}

	for i, segment := range rawSegments[:len(rawSegments)-1] {
		decoded, issue := decodePURLComponent(segment, true, false, fmt.Sprintf("namespace[%d]", i))
		if issue != nil {
			issues = append(issues, *issue)
			continue
		}
		if at := strings.IndexRune(decoded, '@'); at > 0 || strings.Count(decoded, "@") > 1 {
			issues = append(issues, purlIssue{
				Code: CodePURLInvalid, Path: fmt.Sprintf("namespace[%d]", i),
				Message:  "PURL namespace may use @ only as a leading scope marker",
				Evidence: decoded,
			})
			continue
		}
		if parts.Namespace == "" {
			parts.Namespace = decoded
		} else {
			parts.Namespace += "/" + decoded
		}
	}

	if hasQuery {
		if queryRaw == "" {
			issues = append(issues, purlIssue{Code: CodePURLInvalid, Message: "PURL has an empty qualifier section"})
		} else {
			qualifiers, qualifierIssues := parsePURLQualifiers(queryRaw)
			issues = append(issues, qualifierIssues...)
			parts.Qualifiers = qualifiers
		}
	}
	if hasFragment {
		if fragmentRaw == "" {
			issues = append(issues, purlIssue{Code: CodePURLInvalid, Message: "PURL has an empty subpath"})
		} else {
			subpath, subpathIssues := parsePURLSubpath(fragmentRaw)
			issues = append(issues, subpathIssues...)
			parts.Subpath = subpath
		}
	}

	parts.Product = parts.Name
	if parts.Namespace != "" {
		namespaces := strings.Split(parts.Namespace, "/")
		parts.Vendor = strings.TrimPrefix(namespaces[len(namespaces)-1], "@")
	}
	return parts, issues
}

func splitPURLSuffix(value string, delimiter byte) (string, string, bool, *purlIssue) {
	index := strings.IndexByte(value, delimiter)
	if index < 0 {
		return value, "", false, nil
	}
	if strings.IndexByte(value[index+1:], delimiter) >= 0 {
		return "", "", false, &purlIssue{
			Code: CodePURLInvalid, Message: fmt.Sprintf("multiple %q delimiters in PURL", delimiter),
		}
	}
	return value[:index], value[index+1:], true, nil
}

func validPURLTypeSyntax(typ string) bool {
	if typ == "" {
		return false
	}
	for i, r := range typ {
		if r >= 'a' && r <= 'z' {
			continue
		}
		if i > 0 && ((r >= '0' && r <= '9') || r == '+' || r == '.' || r == '-') {
			continue
		}
		return false
	}
	return true
}

// decodePURLComponent rejects percent-encoding of RFC 3986 unreserved
// characters. Path components also reject encoded separators and residual
// percent signs to prevent recursive/double decoding.
func decodePURLComponent(raw string, rejectSeparators, rejectResidualPercent bool, location string) (string, *purlIssue) {
	var out []byte
	for i := 0; i < len(raw); {
		if raw[i] != '%' {
			out = append(out, raw[i])
			i++
			continue
		}
		if i+2 >= len(raw) {
			return "", &purlIssue{
				Code: CodePURLInvalid, Path: location,
				Message: "truncated percent escape in PURL", Evidence: raw[i:],
			}
		}
		high, okHigh := hexNibble(raw[i+1])
		low, okLow := hexNibble(raw[i+2])
		if !okHigh || !okLow {
			return "", &purlIssue{
				Code: CodePURLInvalid, Path: location,
				Message: "invalid percent escape in PURL", Evidence: raw[i : i+3],
			}
		}
		decoded := byte(high<<4 | low)
		switch {
		case isASCIIUnreserved(decoded):
			return "", &purlIssue{
				Code: CodePURLEncodedUnreserved, Path: location,
				Message:  "unreserved character must not be percent-encoded in a PURL",
				Evidence: raw[i : i+3],
			}
		case decoded == '%' && rejectResidualPercent:
			return "", &purlIssue{
				Code: CodePURLInvalid, Path: location,
				Message:  "PURL component contains a recursive percent encoding",
				Evidence: raw[i : i+3],
			}
		case (decoded == '/' || decoded == '\\' || decoded == '?' || decoded == '#') && rejectSeparators:
			return "", &purlIssue{
				Code: CodePURLEncodedSeparator, Path: location,
				Message:  "encoded path separator is not permitted in this PURL component",
				Evidence: raw[i : i+3],
			}
		}
		out = append(out, decoded)
		i += 3
	}
	if !utf8.Valid(out) {
		return "", &purlIssue{
			Code: CodePURLInvalid, Path: location,
			Message: "percent-decoded PURL component is not valid UTF-8", Evidence: raw,
		}
	}
	decodedText := string(out)
	if rejectSeparators && strings.Contains(decodedText, `\`) {
		return "", &purlIssue{
			Code: CodePURLEncodedSeparator, Path: location,
			Message:  "backslash path separator is not permitted in this PURL component",
			Evidence: raw,
		}
	}
	for _, r := range decodedText {
		if isBidiControl(r) || unicode.IsControl(r) {
			return "", &purlIssue{
				Code: CodePURLInvalid, Path: location,
				Message:  "PURL component contains a decoded control character",
				Evidence: fmt.Sprintf("U+%04X", r),
			}
		}
	}
	return decodedText, nil
}

func parsePURLQualifiers(raw string) (map[string]string, []purlIssue) {
	qualifiers := make(map[string]string)
	seenKeys := make(map[string]bool)
	var issues []purlIssue
	for index, item := range strings.Split(raw, "&") {
		location := fmt.Sprintf("qualifier[%d]", index)
		if item == "" {
			issues = append(issues, purlIssue{Code: CodePURLInvalid, Message: "empty PURL qualifier"})
			continue
		}
		if strings.Count(item, "=") != 1 {
			issues = append(issues, purlIssue{
				Code: CodePURLInvalid, Message: "PURL qualifier must contain exactly one =", Evidence: item,
			})
			continue
		}
		pair := strings.SplitN(item, "=", 2)
		key, valueRaw := pair[0], pair[1]
		canonicalKey := strings.ToLower(key)
		if seenKeys[canonicalKey] {
			issues = append(issues, purlIssue{
				Code: CodePURLDuplicateQualifier, Path: location,
				Message: fmt.Sprintf("duplicate PURL qualifier %q", canonicalKey), Evidence: key,
			})
			continue
		}
		seenKeys[canonicalKey] = true
		if !validQualifierKey(key) {
			issues = append(issues, purlIssue{
				Code: CodePURLInvalid, Message: "PURL qualifier key must be lowercase ASCII alphanumeric, '.', '-' or '_'", Evidence: key,
			})
			continue
		}
		value, issue := decodePURLComponent(valueRaw, false, false, location+"/value")
		if issue != nil {
			issues = append(issues, *issue)
			continue
		}
		if value == "" {
			issues = append(issues, purlIssue{
				Code: CodePURLInvalid, Path: location + "/value", Message: "PURL qualifier value is empty",
			})
			continue
		}
		qualifiers[canonicalKey] = value
	}
	return qualifiers, issues
}

func parsePURLSubpath(raw string) (string, []purlIssue) {
	var decodedSegments []string
	var issues []purlIssue
	for index, segment := range strings.Split(raw, "/") {
		location := fmt.Sprintf("subpath[%d]", index)
		if segment == "" {
			issues = append(issues, purlIssue{Code: CodePURLInvalid, Path: location, Message: "empty PURL subpath segment"})
			continue
		}
		if encodedDotDotTraversal(segment) {
			issues = append(issues, purlIssue{
				Code: CodePURLTraversal, Path: location,
				Message:  "PURL subpath contains a percent-encoded parent-directory traversal segment",
				Evidence: segment,
			})
		}
		decoded, issue := decodePURLComponent(segment, true, true, location)
		if issue != nil {
			issues = append(issues, *issue)
			continue
		}
		if decoded == "." || decoded == ".." {
			issues = append(issues, purlIssue{
				Code: CodePURLTraversal, Path: location,
				Message:  "PURL subpath contains a parent-directory traversal segment",
				Evidence: decoded,
			})
			continue
		}
		decodedSegments = append(decodedSegments, decoded)
	}
	return strings.Join(decodedSegments, "/"), issues
}

func encodedDotDotTraversal(segment string) bool {
	replacer := strings.NewReplacer("%2e", ".", "%2E", ".")
	return replacer.Replace(segment) == ".."
}

func validQualifierKey(key string) bool {
	if key == "" {
		return false
	}
	for _, r := range key {
		if (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') ||
			r == '.' || r == '-' || r == '_' {
			continue
		}
		return false
	}
	return true
}

func hexNibble(value byte) (byte, bool) {
	switch {
	case value >= '0' && value <= '9':
		return value - '0', true
	case value >= 'a' && value <= 'f':
		return value - 'a' + 10, true
	case value >= 'A' && value <= 'F':
		return value - 'A' + 10, true
	default:
		return 0, false
	}
}

func isASCIIUnreserved(value byte) bool {
	return (value >= 'a' && value <= 'z') ||
		(value >= 'A' && value <= 'Z') ||
		(value >= '0' && value <= '9') ||
		value == '-' || value == '.' || value == '_' || value == '~'
}
