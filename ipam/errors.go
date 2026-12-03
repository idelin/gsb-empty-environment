package ipam

import "errors"

// Sentinel errors returned by allocator operations. Callers can compare
// returned errors against these values with errors.Is.
var (
	// ErrNoIPAvailable means every configured range is either full or
	// entirely covered by reserved/excluded addresses.
	ErrNoIPAvailable = errors.New("ipam: no free IP address available")

	// ErrIPInUse means a static request targets an address that is
	// already leased to another container.
	ErrIPInUse = errors.New("ipam: IP address already in use")

	// ErrIPReserved means a static request targets a gateway, network,
	// broadcast or excluded address.
	ErrIPReserved = errors.New("ipam: IP address is reserved or excluded")

	// ErrOutOfRange means the requested address belongs to no configured
	// range or falls outside its subnet mask boundary.
	ErrOutOfRange = errors.New("ipam: IP address is outside the configured ranges")

	// ErrLeaseConflict means a replay for an existing
	// (ContainerID, IfName) lease requests a different address of the
	// same address family.
	ErrLeaseConflict = errors.New("ipam: lease replay conflicts with the requested address")
)

// ConfigError describes an invalid allocator configuration. RangeIndex is
// -1 when the error is not tied to a particular Range.
type ConfigError struct {
	RangeIndex int
	Message    string
	Err        error
}

func (e *ConfigError) Error() string {
	if e.RangeIndex >= 0 {
		if e.Err != nil {
			return "ipam: invalid range[" + itoa(e.RangeIndex) + "]: " + e.Message + ": " + e.Err.Error()
		}
		return "ipam: invalid range[" + itoa(e.RangeIndex) + "]: " + e.Message
	}
	if e.Err != nil {
		return "ipam: " + e.Message + ": " + e.Err.Error()
	}
	return "ipam: " + e.Message
}

// Unwrap exposes the wrapped error for errors.Is/errors.As.
func (e *ConfigError) Unwrap() error { return e.Err }

func configError(index int, message string) *ConfigError {
	return &ConfigError{RangeIndex: index, Message: message}
}

func wrapConfigError(index int, message string, err error) *ConfigError {
	return &ConfigError{RangeIndex: index, Message: message, Err: err}
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	neg := i < 0
	if neg {
		i = -i
	}
	var buf [20]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	if neg {
		pos--
		buf[pos] = '-'
	}
	return string(buf[pos:])
}
