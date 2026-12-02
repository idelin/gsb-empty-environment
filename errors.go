package pcepsec

import (
	"errors"
	"fmt"
)

// PCEP error types used by the security verifier.
const (
	ErrorTypeUnknownObject          uint8 = 3
	ErrorTypeNotSupportedObject     uint8 = 4
	ErrorTypePolicyViolation        uint8 = 5
	ErrorTypeMandatoryObjectMissing uint8 = 6
	ErrorTypeInvalidObject          uint8 = 10
	ErrorTypeInvalidOperation       uint8 = 19
	ErrorTypeBadParameterValue      uint8 = 23
)

// Error values used together with the error types above.
const (
	ErrorValueUnknownObjectClass      uint8 = 1
	ErrorValueUnknownObjectType       uint8 = 2
	ErrorValueUnsupportedObject       uint8 = 1
	ErrorValueUnsupportedObjectType   uint8 = 2
	ErrorValueUnauthorizedRequest     uint8 = 1
	ErrorValueMissingLSP              uint8 = 8
	ErrorValueMissingERO              uint8 = 9
	ErrorValueMissingSRP              uint8 = 10
	ErrorValueMissingSymbolicName     uint8 = 14
	ErrorValueBadObject               uint8 = 1
	ErrorValueBadParameter            uint8 = 1
	ErrorValueNonDelegatedLSP         uint8 = 1
	ErrorValueCapabilityNotAdvertised uint8 = 2
	ErrorValueInvalidPLSPID           uint8 = 8
)

// PCEPError carries the Error-Type and Error-Value that should be placed in a
// PCEP-ERROR object (PCErr) when the verifier rejects a message.
type PCEPError struct {
	ErrorType   uint8
	ErrorValue  uint8
	MessageType MessageType
	ObjectClass uint8
	ObjectType  uint8
	Reason      string
}

func (e *PCEPError) Error() string {
	if e == nil {
		return "<nil>"
	}
	reason := e.Reason
	if reason == "" {
		reason = "PCEP verification failed"
	}
	return fmt.Sprintf("PCErr type=%d value=%d: %s", e.ErrorType, e.ErrorValue, reason)
}

// Code returns the PCEP-ERROR Error-Type and Error-Value.
func (e *PCEPError) Code() (errorType, errorValue uint8) {
	if e == nil {
		return 0, 0
	}
	return e.ErrorType, e.ErrorValue
}

// AsPCEPError extracts a *PCEPError from an error chain.
func AsPCEPError(err error) (*PCEPError, bool) {
	var pcepErr *PCEPError
	if errors.As(err, &pcepErr) {
		return pcepErr, true
	}
	return nil, false
}

func newPCEPError(errorType, errorValue uint8, messageType MessageType, reason string) *PCEPError {
	return &PCEPError{
		ErrorType:   errorType,
		ErrorValue:  errorValue,
		MessageType: messageType,
		Reason:      reason,
	}
}
