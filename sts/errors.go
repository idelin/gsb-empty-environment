package sts

import (
	"errors"
	"fmt"
)

// RFC 8693 token exchange grant type.
const GrantTypeTokenExchange = "urn:ietf:params:oauth:grant-type:token-exchange"

// Token type URIs accepted and emitted by the service.
const (
	TokenTypeAccessToken = "urn:ietf:params:oauth:token-type:access_token"
	TokenTypeIDToken     = "urn:ietf:params:oauth:token-type:id_token"
	TokenTypeRefresh     = "urn:ietf:params:oauth:token-type:refresh_token"
)

// Exchange modes derived from the request shape (RFC 8693 Section 1.2).
const (
	ModeDelegation    = "delegation"
	ModeImpersonation = "impersonation"
	ModeSelf          = "self"
)

// RFC 6749 / 8693 error codes.
const (
	ErrInvalidRequest       = "invalid_request"
	ErrInvalidToken         = "invalid_token"
	ErrInvalidScope         = "invalid_scope"
	ErrAccessDenied         = "access_denied"
	ErrUnsupportedGrantType = "unsupported_grant_type"
	ErrUnsupportedTokenType = "unsupported_token_type"
	ErrServerError          = "server_error"
)

// Error is a token-exchange error carrying an OAuth error code and a
// human-readable description. It implements the error and Unwrap contracts.
type Error struct {
	Code        string
	Description string
	Cause       error
}

func (e *Error) Error() string {
	if e.Cause != nil {
		return fmt.Sprintf("sts: %s: %s: %v", e.Code, e.Description, e.Cause)
	}
	return fmt.Sprintf("sts: %s: %s", e.Code, e.Description)
}

func (e *Error) Unwrap() error { return e.Cause }

func stsError(code, description string) *Error {
	return &Error{Code: code, Description: description}
}

func wrapError(code, description string, cause error) *Error {
	return &Error{Code: code, Description: description, Cause: cause}
}

// ErrorCode extracts the OAuth error code from err, or ErrServerError when
// err is not an sts error.
func ErrorCode(err error) string {
	var se *Error
	if errors.As(err, &se) {
		return se.Code
	}
	return ErrServerError
}
