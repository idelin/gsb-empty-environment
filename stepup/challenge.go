package stepup

import (
	"fmt"
	"net/http"
	"strconv"
	"strings"
	"time"
)

const headerWWWAuthenticate = "WWW-Authenticate"

// Challenge is the RFC 9470 step-up challenge state. It serves both as the
// transport representation (HeaderValue and Apply write the HTTP 401
// challenge) and as the binding context for the later step-up verification:
// IssuedAt is the strict auth_time baseline and Subject is the original
// session identity that the fresh credential must match.
type Challenge struct {
	// ID is an optional opaque ticket identifier used by ChallengeStore.
	ID string
	// Scheme is the HTTP authentication scheme (RFC 9470 uses "Bearer").
	Scheme string
	// ErrorCode is the auth-param error code, normally
	// ErrorInsufficientUserAuthentication.
	ErrorCode string
	// ACRValues is the ordered policy ladder snapshot serialized into
	// acr_values as a space-separated list.
	ACRValues []string
	// MaxAge is the policy maximum authentication age snapshot.
	MaxAge time.Duration
	// Reasons are the evaluation failures that triggered this challenge.
	Reasons []FailureReason
	// IssuedAt is the challenge issuance instant and the baseline that the
	// post-step-up auth_time must be strictly greater than.
	IssuedAt time.Time
	// Subject is the verified sub of the session that received the challenge.
	Subject string
}

// NewChallenge builds a canonical challenge for policy. now is the issuance
// instant and becomes the strict auth_time baseline for VerifyStepUp.
func NewChallenge(policy Policy, reasons []FailureReason, now time.Time) Challenge {
	return Challenge{
		Scheme:    SchemeBearer,
		ErrorCode: ErrorInsufficientUserAuthentication,
		ACRValues: append([]string(nil), policy.ACRValues...),
		MaxAge:    policy.MaxAge,
		Reasons:   append([]FailureReason(nil), reasons...),
		IssuedAt:  now,
	}
}

// NewChallengeForClaims builds a challenge and binds it to the subject of the
// original verified credential that triggered the challenge. The returned
// challenge is the binding context later passed to VerifyStepUp.
func NewChallengeForClaims(policy Policy, original Claims, reasons []FailureReason, now time.Time) Challenge {
	challenge := NewChallenge(policy, reasons, now)
	challenge.Subject = original.Subject
	return challenge
}

// HeaderValue returns the canonical single-line WWW-Authenticate field value,
// for example:
//
//	Bearer error="insufficient_user_authentication", acr_values="loa1 loa2", max_age="300"
//
// Every parameter value is rendered as an RFC 9110 quoted-string with
// quoted-pair escaping, and CR/LF/control bytes are neutralized so that
// policy values can never inject additional response headers.
func (c Challenge) HeaderValue() string {
	scheme := c.Scheme
	if scheme == "" {
		scheme = SchemeBearer
	}
	errorCode := c.ErrorCode
	if errorCode == "" {
		errorCode = ErrorInsufficientUserAuthentication
	}
	var builder strings.Builder
	builder.WriteString(scheme)
	builder.WriteString(` error=`)
	builder.WriteString(QuoteParameterValue(errorCode))
	builder.WriteString(", acr_values=")
	builder.WriteString(QuoteParameterValue(strings.Join(c.ACRValues, " ")))
	builder.WriteString(", max_age=")
	builder.WriteString(QuoteParameterValue(strconv.FormatInt(int64(c.MaxAge/time.Second), 10)))
	return builder.String()
}

// Apply sets the WWW-Authenticate header on w and sends HTTP 401. It does not
// write a response body.
func (c Challenge) Apply(w http.ResponseWriter) {
	w.Header().Set(headerWWWAuthenticate, c.HeaderValue())
	w.WriteHeader(http.StatusUnauthorized)
}

// QuoteParameterValue renders value as an RFC 9110 quoted-string including
// the surrounding double quotes. Double quotes and backslashes are escaped
// with quoted-pair; carriage returns, line feeds and other control bytes are
// replaced with '?' because they are neither legal qdtext nor legal
// quoted-pair targets and would otherwise enable header injection.
func QuoteParameterValue(value string) string {
	return `"` + escapeQuotedContent(value) + `"`
}

func escapeQuotedContent(value string) string {
	var builder strings.Builder
	builder.Grow(len(value) + 4)
	for i := 0; i < len(value); i++ {
		ch := value[i]
		switch ch {
		case '"', '\\':
			builder.WriteByte('\\')
			builder.WriteByte(ch)
		case '\t':
			// HTAB is allowed as qdtext.
			builder.WriteByte(ch)
		case '\r', '\n':
			builder.WriteByte('?')
		default:
			if ch < 0x20 || ch == 0x7f {
				builder.WriteByte('?')
			} else {
				// Bytes >= 0x80 are RFC 9110 obs-text and are preserved.
				builder.WriteByte(ch)
			}
		}
	}
	return builder.String()
}

// ParsedChallenge is the decoded form of a WWW-Authenticate challenge value.
type ParsedChallenge struct {
	Scheme string
	Params map[string]string
}

// ParseChallengeHeader parses a single WWW-Authenticate field value containing
// one auth challenge with auth-param lists. Quoted-strings are unescaped per
// RFC 9110. Parameter names are lower-cased for lookup.
func ParseChallengeHeader(value string) (ParsedChallenge, error) {
	trimmed := strings.TrimSpace(value)
	if trimmed == "" {
		return ParsedChallenge{}, fmt.Errorf("stepup: empty WWW-Authenticate header")
	}
	scheme, rest, found := strings.Cut(trimmed, " ")
	if !found {
		return ParsedChallenge{Scheme: scheme, Params: map[string]string{}}, nil
	}
	params, err := parseAuthParams(rest)
	if err != nil {
		return ParsedChallenge{}, err
	}
	return ParsedChallenge{Scheme: scheme, Params: params}, nil
}

func parseAuthParams(input string) (map[string]string, error) {
	params := make(map[string]string)
	i := 0
	for i < len(input) {
		for i < len(input) && isOWSOrComma(input[i]) {
			i++
		}
		if i >= len(input) {
			break
		}
		keyStart := i
		for i < len(input) && input[i] != '=' && !isOWSOrComma(input[i]) {
			i++
		}
		key := input[keyStart:i]
		if key == "" {
			return nil, fmt.Errorf("stepup: malformed challenge parameters near %q", input[i:])
		}
		for i < len(input) && isOWS(input[i]) {
			i++
		}
		if i >= len(input) || input[i] != '=' {
			return nil, fmt.Errorf("stepup: expected '=' after challenge parameter %q", key)
		}
		i++
		for i < len(input) && isOWS(input[i]) {
			i++
		}

		var paramValue string
		if i < len(input) && input[i] == '"' {
			decoded, next, err := parseQuotedString(input, i)
			if err != nil {
				return nil, err
			}
			paramValue = decoded
			i = next
		} else {
			valueStart := i
			for i < len(input) && input[i] != ',' && !isOWS(input[i]) {
				i++
			}
			paramValue = input[valueStart:i]
		}
		params[strings.ToLower(key)] = paramValue
	}
	return params, nil
}

func parseQuotedString(input string, start int) (string, int, error) {
	// input[start] == '"'
	i := start + 1
	var builder strings.Builder
	for i < len(input) {
		ch := input[i]
		if ch == '"' {
			return builder.String(), i + 1, nil
		}
		if ch == '\\' && i+1 < len(input) {
			// quoted-pair: the escaped byte is taken literally.
			i++
			builder.WriteByte(input[i])
			i++
			continue
		}
		builder.WriteByte(ch)
		i++
	}
	return "", 0, fmt.Errorf("stepup: unterminated quoted-string in WWW-Authenticate value")
}

func isOWS(ch byte) bool { return ch == ' ' || ch == '\t' }

func isOWSOrComma(ch byte) bool { return isOWS(ch) || ch == ',' }

// ParseACRValues splits an acr_values parameter value into the ordered ACR
// list using whitespace as the separator.
func ParseACRValues(value string) []string {
	return strings.Fields(value)
}
