package mailauth

import (
	"fmt"
	"time"
)

// AuthenticateOptions supplies externally resolved data. DMARC record lookup
// and SPF evaluation remain caller responsibilities so the package never makes
// network requests.
type AuthenticateOptions struct {
	Now             time.Time
	SPF             SPFResult
	DMARC           *DMARCRecord
	DMARCRecordText string
	KeyResolver     DKIMKeyResolver
}

// AuthenticationResult is the end-to-end gateway decision for one wire message.
type AuthenticationResult struct {
	Message      *Message         `json:"-"`
	MessageAudit MessageAudit     `json:"message_audit"`
	DKIM         []*DKIMResult    `json:"dkim"`
	DMARC        *DMARCEvaluation `json:"dmarc,omitempty"`
	Action       PolicyAction     `json:"action"`
	Findings     []Finding        `json:"findings,omitempty"`
}

// Authenticate parses, audits, verifies all DKIM signatures, and evaluates
// DMARC. Truncation and multi-header oversigning attacks force reject even
// when the published DMARC policy is p=none.
func Authenticate(raw []byte, options AuthenticateOptions) (*AuthenticationResult, error) {
	now := options.Now
	if now.IsZero() {
		now = time.Now()
	}
	result := &AuthenticationResult{Action: ActionNone}

	message, err := ParseMessage(raw)
	if err != nil {
		result.Action = ActionReject
		result.Findings = append(result.Findings, finding(
			CodeMalformedMessage, SeverityCritical, -1, "",
			"raw message cannot be parsed: "+err.Error(),
		))
		return result, err
	}
	result.Message = message
	result.MessageAudit = AuditMessage(message)
	result.Findings = append(result.Findings, result.MessageAudit.Findings...)

	result.DKIM = VerifyAllDKIM(message, options.KeyResolver, now)
	for _, dkim := range result.DKIM {
		result.Findings = append(result.Findings, dkim.Findings...)
	}

	record := options.DMARC
	if record == nil && options.DMARCRecordText != "" {
		parsed, parseErr := ParseDMARCRecord(options.DMARCRecordText)
		if parseErr != nil {
			result.Findings = append(result.Findings, finding(
				CodeDMARCParseError, SeverityCritical, -1, "",
				parseErr.Error(),
			))
		} else {
			record = parsed
		}
	}

	result.DMARC = EvaluateDMARC(DMARCInput{
		FromDomain: result.MessageAudit.FromDomain,
		Record:     record,
		SPF:        options.SPF,
		DKIM:       result.DKIM,
	})
	result.Findings = append(result.Findings, result.DMARC.Findings...)
	result.Action = result.DMARC.Action

	forceReject := !result.MessageAudit.Valid
	attackFinding := ""
	for _, dkim := range result.DKIM {
		if dkim.HasAttack(CodeBodyLengthTruncationAttack) {
			forceReject = true
			attackFinding = "body-length truncation attack"
			break
		}
		if dkim.HasAttack(CodeHeaderOversigningAttack) {
			forceReject = true
			attackFinding = "header oversigning attack"
			break
		}
	}
	if forceReject {
		result.Action = ActionReject
		reason := "message header ambiguity or structural invalidity"
		if attackFinding != "" {
			reason = attackFinding
		}
		result.Findings = append(result.Findings, finding(
			CodeFinalRejectDueToAttack, SeverityCritical, -1, "",
			fmt.Sprintf("final action forced to reject due to %s", reason),
		))
	}
	return result, nil
}

// AuthenticateMessage is an alias for Authenticate.
func AuthenticateMessage(raw []byte, options AuthenticateOptions) (*AuthenticationResult, error) {
	return Authenticate(raw, options)
}
