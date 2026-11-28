package mailauth

import (
	"net/mail"
	"strings"
)

// MessageAudit is the structural and sender-identity assessment of a parsed
// message. Valid is false when a critical ambiguity exists, even if a DKIM
// signature happens to verify over only one of the ambiguous fields.
type MessageAudit struct {
	Valid              bool          `json:"valid"`
	From               *mail.Address `json:"from,omitempty"`
	FromDomain         string        `json:"from_domain,omitempty"`
	DuplicateFrom      bool          `json:"duplicate_from"`
	DuplicateSingleton []string      `json:"duplicate_singleton,omitempty"`
	Findings           []Finding     `json:"findings,omitempty"`
}

// AuditMessage performs strict RFC 5322 sender/header checks on a parsed
// message. It does not attempt to repair malformed input.
func AuditMessage(message *Message) MessageAudit {
	audit := MessageAudit{Valid: true}
	if message == nil {
		audit.Valid = false
		audit.Findings = append(audit.Findings, finding(
			CodeMalformedMessage, SeverityCritical, -1, "",
			"message is nil",
		))
		return audit
	}

	fromFields := message.HeadersNamed("from")
	switch len(fromFields) {
	case 0:
		audit.Valid = false
		audit.Findings = append(audit.Findings, finding(
			CodeMissingFromHeader, SeverityCritical, -1, "From",
			"message has no From header",
		))
	case 1:
		audit.From, audit.FromDomain, audit.Findings = auditFromField(
			fromFields[0], audit.Findings,
		)
		if audit.From == nil {
			audit.Valid = false
		}
	default:
		audit.Valid = false
		audit.DuplicateFrom = true
		audit.Findings = append(audit.Findings, finding(
			CodeDuplicateFromHeader, SeverityCritical, fromFields[0].Index, "From",
			"RFC 5322 permits exactly one From header; duplicate From headers create an unsigned-display ambiguity",
		))
		for _, field := range fromFields[1:] {
			audit.Findings = append(audit.Findings, finding(
				CodeDuplicateSingletonHeader, SeverityCritical, field.Index, "From",
				"additional From header",
			))
		}
		// Still inspect the first field so callers can report the visible
		// identity, but the message remains untrusted.
		audit.From, audit.FromDomain, audit.Findings = auditFromField(
			fromFields[0], audit.Findings,
		)
	}

	for _, name := range []string{
		"sender", "reply-to", "subject", "date", "message-id", "to", "cc", "bcc",
	} {
		fields := message.HeadersNamed(name)
		if len(fields) < 2 {
			continue
		}
		audit.DuplicateSingleton = append(audit.DuplicateSingleton, name)
		audit.Valid = false
		for _, field := range fields[1:] {
			audit.Findings = append(audit.Findings, finding(
				CodeDuplicateSingletonHeader, SeverityCritical, field.Index, field.RawName,
				"RFC 5322 singleton header appears more than once; an unsigned copy may override the signed copy in a MUA",
			))
		}
	}

	for _, f := range audit.Findings {
		if f.Severity == SeverityCritical {
			audit.Valid = false
			break
		}
	}
	if audit.Valid {
		audit.Findings = append(audit.Findings, finding(
			CodeHeaderAuditPass, SeverityInfo, -1, "",
			"message has one unambiguous From header and no duplicate singleton headers",
		))
	}
	return audit
}

// Audit is a convenience method for AuditMessage.
func (m *Message) Audit() MessageAudit {
	return AuditMessage(m)
}

func auditFromField(field *HeaderField, findings []Finding) (*mail.Address, string, []Finding) {
	if field == nil {
		return nil, "", findings
	}
	value := strings.TrimSpace(field.Value)
	if value == "" {
		findings = append(findings, finding(
			CodeInvalidFromHeader, SeverityCritical, field.Index, "From",
			"From header value is empty",
		))
		return nil, "", findings
	}

	scan := scanAddressSyntax(value)
	if !scan.balanced {
		findings = append(findings, finding(
			CodeInvalidFromHeader, SeverityCritical, field.Index, "From",
			"From header has unbalanced quotes, comments, or angle brackets",
		))
		return nil, "", findings
	}
	if scan.topLevelColon {
		findings = append(findings, finding(
			CodeInvalidFromHeader, SeverityCritical, field.Index, "From",
			"From header uses group syntax; From must be a single mailbox",
		))
		return nil, "", findings
	}
	if scan.emptyQuotedDisplay {
		findings = append(findings, finding(
			CodeFromDisplayNameConfusion, SeverityCritical, field.Index, "From",
			"empty quoted display name is ambiguous and is not accepted",
		))
	}
	for _, comment := range scan.comments {
		if containsAddressLike(comment) || strings.ContainsAny(comment, "<>") {
			findings = append(findings, finding(
				CodeFromCommentConfusion, SeverityCritical, field.Index, "From",
				"comment contains an address or angle-bracket text that can confuse sender display",
			))
		}
	}

	addresses, err := mail.ParseAddressList(value)
	if err != nil {
		findings = append(findings, finding(
			CodeInvalidFromHeader, SeverityCritical, field.Index, "From",
			"cannot parse From as an RFC 5322 mailbox: "+err.Error(),
		))
		return nil, "", findings
	}
	if len(addresses) != 1 {
		findings = append(findings, finding(
			CodeMultipleFromAddresses, SeverityCritical, field.Index, "From",
			"From header contains more than one mailbox",
		))
		if len(addresses) == 0 {
			return nil, "", findings
		}
	}
	if len(addresses) == 0 || addresses[0] == nil {
		return nil, "", findings
	}

	address := addresses[0]
	at := strings.LastIndexByte(address.Address, '@')
	if at <= 0 || at == len(address.Address)-1 {
		findings = append(findings, finding(
			CodeInvalidFromHeader, SeverityCritical, field.Index, "From",
			"From mailbox does not contain a non-empty local part and domain",
		))
		return nil, "", findings
	}
	local := address.Address[:at]
	domain := strings.ToLower(strings.TrimSpace(address.Address[at+1:]))
	if !validMailboxLocal(local) || !validDomainName(domain) {
		findings = append(findings, finding(
			CodeInvalidFromHeader, SeverityCritical, field.Index, "From",
			"From mailbox local part or domain is malformed",
		))
		return nil, "", findings
	}

	// Display names and comments must not carry a second identity. This is the
	// classic "Victim <attacker@evil>" / "victim@corp (attacker@evil)" BEC
	// presentation trick.
	if strings.ContainsAny(address.Name, "@<>") {
		findings = append(findings, finding(
			CodeFromDisplayNameConfusion, SeverityCritical, field.Index, "From",
			"display name contains an address-like token or angle brackets",
		))
	}
	if scan.hasAddressLikeOutsideMailbox(value, address.Address) {
		findings = append(findings, finding(
			CodeFromDisplayNameConfusion, SeverityCritical, field.Index, "From",
			"header contains an address-like token outside the actual mailbox",
		))
	}

	return address, domainOf(address.Address), findings
}

type addressSyntaxScan struct {
	balanced           bool
	topLevelColon      bool
	emptyQuotedDisplay bool
	comments           []string
}

func scanAddressSyntax(value string) addressSyntaxScan {
	scan := addressSyntaxScan{balanced: true}
	var comment strings.Builder
	commentDepth := 0
	inComment := false
	inQuote := false
	escaped := false
	quoteStart := -1
	angleDepth := 0

	for i := 0; i < len(value); i++ {
		c := value[i]
		if inComment {
			if escaped {
				comment.WriteByte(c)
				escaped = false
				continue
			}
			switch c {
			case '\\':
				escaped = true
			case '(':
				commentDepth++
				comment.WriteByte(c)
			case ')':
				commentDepth--
				if commentDepth == 0 {
					inComment = false
					scan.comments = append(scan.comments, comment.String())
					comment.Reset()
				} else {
					comment.WriteByte(c)
				}
			default:
				comment.WriteByte(c)
			}
			continue
		}
		if inQuote {
			if escaped {
				escaped = false
				continue
			}
			switch c {
			case '\\':
				escaped = true
			case '"':
				inQuote = false
				if quoteStart >= 0 && i == quoteStart+1 {
					scan.emptyQuotedDisplay = true
				}
			}
			continue
		}
		switch c {
		case '"':
			inQuote = true
			quoteStart = i
		case '(':
			inComment = true
			commentDepth = 1
		case '<':
			angleDepth++
		case '>':
			angleDepth--
			if angleDepth < 0 {
				scan.balanced = false
			}
		case ':':
			if angleDepth == 0 {
				scan.topLevelColon = true
			}
		}
	}
	if inComment || inQuote || angleDepth != 0 {
		scan.balanced = false
	}
	return scan
}

func (s addressSyntaxScan) hasAddressLikeOutsideMailbox(value, actual string) bool {
	actual = strings.ToLower(actual)
	value = strings.ToLower(value)
	// Remove the actual mailbox address, then look for another addr-spec in the
	// remaining presentation text. This catches quoted/escaped display names
	// that net/mail may otherwise unwrap.
	search := strings.ReplaceAll(value, actual, "")
	for i := 0; i < len(search); i++ {
		if search[i] != '@' {
			continue
		}
		left := i - 1
		for left >= 0 && isAddressToken(search[left]) {
			left--
		}
		right := i + 1
		for right < len(search) && isAddressToken(search[right]) {
			right++
		}
		if i-left > 1 && right-i > 1 {
			return true
		}
	}
	return false
}

func containsAddressLike(s string) bool {
	s = strings.TrimSpace(s)
	for i := 0; i < len(s); i++ {
		if s[i] != '@' {
			continue
		}
		left := i - 1
		for left >= 0 && isAddressToken(s[left]) {
			left--
		}
		right := i + 1
		for right < len(s) && isAddressToken(s[right]) {
			right++
		}
		if i-left > 1 && right-i > 1 {
			return true
		}
	}
	return false
}

func isAddressToken(c byte) bool {
	switch {
	case c >= 'a' && c <= 'z':
		return true
	case c >= 'A' && c <= 'Z':
		return true
	case c >= '0' && c <= '9':
		return true
	}
	return strings.ContainsRune("!#$%&'*+-/=?^_`{|}~.", rune(c))
}

func validMailboxLocal(local string) bool {
	local = strings.TrimSpace(local)
	if local == "" {
		return false
	}
	for i := 0; i < len(local); i++ {
		if local[i] < 33 || local[i] > 126 {
			return false
		}
	}
	return true
}

// validDomainName validates a DNS-style domain without accepting wildcards,
// spaces, IP literals, or trailing dots.
func validDomainName(domain string) bool {
	if domain == "" || strings.HasPrefix(domain, "[") {
		return false
	}
	if len(domain) > 253 {
		return false
	}
	labels := strings.Split(domain, ".")
	if len(labels) == 0 {
		return false
	}
	for _, label := range labels {
		if label == "" || len(label) > 63 {
			return false
		}
		if label[0] == '-' || label[len(label)-1] == '-' {
			return false
		}
		for i := 0; i < len(label); i++ {
			c := label[i]
			if (c >= 'a' && c <= 'z') ||
				(c >= 'A' && c <= 'Z') ||
				(c >= '0' && c <= '9') ||
				c == '-' {
				continue
			}
			return false
		}
	}
	return true
}

func domainOf(address string) string {
	at := strings.LastIndexByte(address, '@')
	if at < 0 || at == len(address)-1 {
		return ""
	}
	return strings.ToLower(strings.TrimSpace(address[at+1:]))
}
