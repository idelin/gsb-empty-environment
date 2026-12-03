package sbomguard

import (
	"fmt"
	"strings"
	"unicode"
)

type licenseTokenKind int

const (
	licenseTokenIdent licenseTokenKind = iota
	licenseTokenLParen
	licenseTokenRParen
)

type licenseToken struct {
	Kind  licenseTokenKind
	Value string
}

type licenseParser struct {
	tokens     []licenseToken
	position   int
	licenseIDs []string
}

func validateLicenseExpression(expression, path, componentID string, policy effectivePolicy, report *Report) {
	tokens, err := tokenizeLicenseExpression(expression)
	if err != nil {
		addFinding(report, CodeLicenseInvalid, SeverityError, path, componentID,
			"invalid SPDX license expression", err.Error())
		return
	}
	parser := &licenseParser{tokens: tokens}
	if message := parser.parse(); message != "" {
		addFinding(report, CodeLicenseInvalid, SeverityError, path, componentID,
			message, expression)
		return
	}
	if len(policy.licenses) == 0 {
		return
	}
	for _, id := range parser.licenseIDs {
		if !policy.licenses[id] {
			addFinding(report, CodeLicenseDenied, SeverityError, path, componentID,
				fmt.Sprintf("license %q is not allowed by policy", id), id)
		}
	}
}

func tokenizeLicenseExpression(expression string) ([]licenseToken, error) {
	if strings.TrimSpace(expression) == "" {
		return nil, fmt.Errorf("license expression is empty")
	}
	var tokens []licenseToken
	for index := 0; index < len(expression); {
		r := rune(expression[index])
		if r < utf8RuneSelf {
			switch {
			case unicode.IsSpace(r):
				index++
				continue
			case r == '(':
				tokens = append(tokens, licenseToken{Kind: licenseTokenLParen, Value: "("})
				index++
				continue
			case r == ')':
				tokens = append(tokens, licenseToken{Kind: licenseTokenRParen, Value: ")"})
				index++
				continue
			}
		}
		start := index
		for index < len(expression) {
			ch := rune(expression[index])
			if ch >= utf8RuneSelf || unicode.IsSpace(ch) || ch == '(' || ch == ')' {
				break
			}
			if !validLicenseIdentifierRune(ch) {
				return nil, fmt.Errorf("invalid character %q in license expression", ch)
			}
			index++
		}
		if start == index {
			return nil, fmt.Errorf("unexpected character %q in license expression", expression[index])
		}
		tokens = append(tokens, licenseToken{Kind: licenseTokenIdent, Value: expression[start:index]})
	}
	return tokens, nil
}

func validLicenseIdentifierRune(r rune) bool {
	return (r >= 'a' && r <= 'z') ||
		(r >= 'A' && r <= 'Z') ||
		(r >= '0' && r <= '9') ||
		r == '.' || r == '-' || r == '+' || r == ':' || r == '_'
}

func (p *licenseParser) parse() string {
	if message := p.parseOr(); message != "" {
		return message
	}
	if p.position != len(p.tokens) {
		return fmt.Sprintf("unexpected token %q after license expression", p.current().Value)
	}
	return ""
}

func (p *licenseParser) parseOr() string {
	if message := p.parseAnd(); message != "" {
		return message
	}
	for p.matchOperator("OR") {
		if message := p.parseAnd(); message != "" {
			return message
		}
	}
	return ""
}

func (p *licenseParser) parseAnd() string {
	if message := p.parseWith(); message != "" {
		return message
	}
	for p.matchOperator("AND") {
		if message := p.parseWith(); message != "" {
			return message
		}
	}
	return ""
}

func (p *licenseParser) parseWith() string {
	simple, id, message := p.parsePrimary()
	if message != "" {
		return message
	}
	if id != "" {
		p.licenseIDs = append(p.licenseIDs, id)
	}
	if !p.matchOperator("WITH") {
		return ""
	}
	if !simple {
		return "WITH may only follow a single license identifier"
	}
	if p.position >= len(p.tokens) || p.current().Kind != licenseTokenIdent {
		return "WITH must be followed by a license exception identifier"
	}
	exception := p.current().Value
	if isLicenseOperator(exception) || !validSPDXIdentifier(exception) {
		return "WITH must be followed by a license exception identifier"
	}
	p.position++
	return ""
}

func (p *licenseParser) parsePrimary() (bool, string, string) {
	if p.position >= len(p.tokens) {
		return false, "", "license expression ends where an operand was expected"
	}
	token := p.current()
	switch token.Kind {
	case licenseTokenLParen:
		p.position++
		if p.position < len(p.tokens) && p.current().Kind == licenseTokenRParen {
			return false, "", "empty parenthesized license expression"
		}
		if message := p.parseOr(); message != "" {
			return false, "", message
		}
		if p.position >= len(p.tokens) || p.current().Kind != licenseTokenRParen {
			return false, "", "missing closing parenthesis in license expression"
		}
		p.position++
		return false, "", ""
	case licenseTokenRParen:
		return false, "", "unexpected closing parenthesis in license expression"
	case licenseTokenIdent:
		if isLicenseOperator(token.Value) {
			return false, "", fmt.Sprintf("operator %s appears where a license identifier was expected", token.Value)
		}
		if !validSPDXIdentifier(token.Value) {
			return false, "", fmt.Sprintf("malformed license identifier %q", token.Value)
		}
		p.position++
		return true, token.Value, ""
	default:
		return false, "", "invalid license token"
	}
}

func (p *licenseParser) matchOperator(operator string) bool {
	if p.position < len(p.tokens) && p.current().Kind == licenseTokenIdent && p.current().Value == operator {
		p.position++
		return true
	}
	return false
}

func (p *licenseParser) current() licenseToken {
	return p.tokens[p.position]
}

func isLicenseOperator(value string) bool {
	return value == "AND" || value == "OR" || value == "WITH"
}

func validSPDXIdentifier(value string) bool {
	if value == "" || isLicenseOperator(value) {
		return false
	}
	if strings.HasPrefix(value, "DocumentRef-") {
		parts := strings.SplitN(value, ":", 2)
		if len(parts) != 2 {
			return false
		}
		if !validReferenceName(strings.TrimPrefix(parts[0], "DocumentRef-")) {
			return false
		}
		if !strings.HasPrefix(parts[1], "LicenseRef-") {
			return false
		}
		return validReferenceName(strings.TrimPrefix(parts[1], "LicenseRef-"))
	}
	if strings.Contains(value, ":") {
		return false
	}
	if strings.HasPrefix(value, "LicenseRef-") {
		return validReferenceName(strings.TrimPrefix(value, "LicenseRef-"))
	}
	base := strings.TrimSuffix(value, "+")
	if base == value && strings.HasSuffix(value, "+") {
		return false
	}
	return validReferenceName(base)
}

func validReferenceName(value string) bool {
	if value == "" {
		return false
	}
	hasAlphanumeric := false
	for _, r := range value {
		if r >= 'a' && r <= 'z' || r >= 'A' && r <= 'Z' || r >= '0' && r <= '9' {
			hasAlphanumeric = true
			continue
		}
		if r == '.' || r == '-' || r == '_' {
			continue
		}
		return false
	}
	return hasAlphanumeric
}

const utf8RuneSelf = 0x80
