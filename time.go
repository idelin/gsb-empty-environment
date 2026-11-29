package kerberos

import (
	"fmt"
	"time"
)

const kerberosTimeLayout = "20060102150405Z"

// MaxClockSkewDefault is the default allowed clock skew for ticket validation.
const MaxClockSkewDefault = 300 * time.Second

// MaxTicketLifetimeDefault is the default upper bound on a single ticket's
// start-to-end lifetime.  Deployments should usually lower or explicitly set
// this policy value.
const MaxTicketLifetimeDefault = 10 * time.Hour

// ParseKerberosTime parses the strict RFC 4120 KerberosTime textual form
// YYYYMMDDHHMMSSZ.  Only UTC, whole-second times are accepted.
func ParseKerberosTime(value string) (time.Time, error) {
	if len(value) != len(kerberosTimeLayout) {
		return time.Time{}, fmt.Errorf("%w: KerberosTime must be YYYYMMDDHHMMSSZ", ErrTicketTime)
	}
	if value[14] != 'Z' {
		return time.Time{}, fmt.Errorf("%w: KerberosTime must end in Z", ErrTicketTime)
	}
	for i := 0; i < 14; i++ {
		if value[i] < '0' || value[i] > '9' {
			return time.Time{}, fmt.Errorf("%w: non-digit in KerberosTime", ErrTicketTime)
		}
	}

	year := int(value[0]-'0')*1000 + int(value[1]-'0')*100 +
		int(value[2]-'0')*10 + int(value[3]-'0')
	month := int(value[4]-'0')*10 + int(value[5]-'0')
	day := int(value[6]-'0')*10 + int(value[7]-'0')
	hour := int(value[8]-'0')*10 + int(value[9]-'0')
	minute := int(value[10]-'0')*10 + int(value[11]-'0')
	second := int(value[12]-'0')*10 + int(value[13]-'0')

	t := time.Date(year, time.Month(month), day, hour, minute, second, 0, time.UTC)
	if t.Year() != year || int(t.Month()) != month || t.Day() != day ||
		t.Hour() != hour || t.Minute() != minute || t.Second() != second {
		return time.Time{}, fmt.Errorf("%w: invalid calendar time", ErrTicketTime)
	}
	return t, nil
}

// FormatKerberosTime formats a time in the canonical RFC 4120 form.
func FormatKerberosTime(t time.Time) string {
	return t.UTC().Format(kerberosTimeLayout)
}

// TicketPolicy controls ticket time-window validation.
type TicketPolicy struct {
	// MaxClockSkew is the maximum tolerated clock difference.  Zero selects
	// MaxClockSkewDefault; a negative value is invalid.
	MaxClockSkew time.Duration
	// MaxTicketLifetime is the maximum endtime-starttime interval.  Zero
	// selects MaxTicketLifetimeDefault; a negative value is invalid.
	MaxTicketLifetime time.Duration
	// Now is the validation clock.  Zero selects time.Now().
	Now time.Time
}

// DefaultTicketPolicy returns the default skew and lifetime policy.
func DefaultTicketPolicy() TicketPolicy {
	return TicketPolicy{
		MaxClockSkew:      MaxClockSkewDefault,
		MaxTicketLifetime: MaxTicketLifetimeDefault,
	}
}

func (p TicketPolicy) normalized() (TicketPolicy, error) {
	if p.MaxClockSkew < 0 {
		return TicketPolicy{}, fmt.Errorf("%w: negative max clock skew", ErrTicketTime)
	}
	if p.MaxTicketLifetime < 0 {
		return TicketPolicy{}, fmt.Errorf("%w: negative max ticket lifetime", ErrTicketTime)
	}
	if p.MaxClockSkew == 0 {
		p.MaxClockSkew = MaxClockSkewDefault
	}
	if p.MaxTicketLifetime == 0 {
		p.MaxTicketLifetime = MaxTicketLifetimeDefault
	}
	if p.Now.IsZero() {
		p.Now = time.Now()
	}
	p.Now = p.Now.UTC()
	return p, nil
}

func validateTicketTimes(flags TicketFlags, authTime time.Time, startTime, endTime *time.Time, renewTill *time.Time, policy TicketPolicy) error {
	p, err := policy.normalized()
	if err != nil {
		return err
	}
	if authTime.IsZero() || endTime == nil || endTime.IsZero() {
		return fmt.Errorf("%w: incomplete ticket times", ErrTicketTime)
	}

	start := authTime
	if startTime != nil {
		start = *startTime
	}
	if start.IsZero() {
		return fmt.Errorf("%w: zero starttime", ErrTicketTime)
	}
	if endTime.Before(start) || endTime.Equal(start) {
		return fmt.Errorf("%w: endtime must be after starttime", ErrTicketTime)
	}
	if authTime.After(start) {
		return fmt.Errorf("%w: authtime must not be after starttime", ErrTicketTime)
	}

	lifetime := endTime.Sub(start)
	if lifetime > p.MaxTicketLifetime {
		return fmt.Errorf("%w: lifetime %s exceeds policy %s", ErrTicketTime, lifetime, p.MaxTicketLifetime)
	}

	lower := start.Add(-p.MaxClockSkew)
	upper := endTime.Add(p.MaxClockSkew)
	if p.Now.Before(lower) {
		return fmt.Errorf("%w: ticket is not yet valid", ErrTicketTime)
	}
	if p.Now.After(upper) {
		return fmt.Errorf("%w: ticket has expired", ErrTicketTime)
	}

	if flags.Has(FlagPostdated) {
		return fmt.Errorf("%w: postdated ticket is not active", ErrTicketTime)
	}
	if flags.Has(FlagInvalid) {
		return fmt.Errorf("%w: invalid-flag ticket is not active", ErrTicketTime)
	}

	if renewTill != nil {
		if !flags.Has(FlagRenewable) {
			return fmt.Errorf("%w: renew-till present without renewable flag", ErrTicketTime)
		}
		if renewTill.Before(*endTime) {
			return fmt.Errorf("%w: renew-till precedes endtime", ErrTicketTime)
		}
	}
	return nil
}

// Validate checks the ticket flags and time window against policy.
func (t *EncTicketPart) Validate(policy TicketPolicy) error {
	if t == nil {
		return fmt.Errorf("%w: nil EncTicketPart", ErrInvalidTicket)
	}
	return validateTicketTimes(t.Flags, t.AuthTime, t.StartTime, &t.EndTime, t.RenewTill, policy)
}

// Validate checks the decrypted KDC reply-part time window against policy.
func (p *EncKDCRepPart) Validate(policy TicketPolicy) error {
	if p == nil {
		return fmt.Errorf("%w: nil EncKDCRepPart", ErrInvalidTicket)
	}
	return validateTicketTimes(p.Flags, p.AuthTime, p.StartTime, &p.EndTime, p.RenewTill, policy)
}

// ValidateNonce rejects a KDC response whose nonce does not match the request.
func (p *EncKDCRepPart) ValidateNonce(expected uint32) error {
	if p == nil {
		return fmt.Errorf("%w: nil EncKDCRepPart", ErrNonceMismatch)
	}
	if p.Nonce != expected {
		return fmt.Errorf("%w: got %d, want %d", ErrNonceMismatch, p.Nonce, expected)
	}
	return nil
}
