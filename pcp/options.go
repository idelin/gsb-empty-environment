package pcp

import (
	"encoding/binary"
	"fmt"
)

const (
	optionHeaderSize   = 4
	preferFailureSize  = 0
	filterDataSize     = 20
	thirdPartyDataSize = 16
)

// Option is one PCP option. Code is the seven-bit option code; Optional
// encodes the O bit. Data contains the semantic option data without
// zero padding.
type Option struct {
	Code     OptionCode
	Optional bool
	Data     []byte
}

// Clone returns a deep copy of the option.
func (o Option) Clone() Option {
	copied := o
	if o.Data != nil {
		copied.Data = append([]byte(nil), o.Data...)
	}
	return copied
}

// Filter describes one FILTER allowlist entry: a remote peer port and
// 128-bit remote IP address. A zero port or wildcard address matches
// any value.
type Filter struct {
	RemotePort uint16
	RemoteAddr Address
}

// Matches reports whether the remote endpoint is permitted by the filter.
func (f Filter) Matches(remoteAddr Address, remotePort uint16) bool {
	if f.RemotePort != 0 && f.RemotePort != remotePort {
		return false
	}
	if !f.RemoteAddr.IsWildcard() && f.RemoteAddr != remoteAddr {
		return false
	}
	return true
}

// PreferFailureOption returns the zero-length PREFER_FAILURE option.
func PreferFailureOption() Option {
	return Option{Code: OptionPreferFailure}
}

// NewFilterOption encodes one RFC 6887 FILTER option. The 16 reserved
// data bits are transmitted as zero.
func NewFilterOption(remoteAddr Address, remotePort uint16) Option {
	data := make([]byte, filterDataSize)
	binary.BigEndian.PutUint16(data[2:4], remotePort)
	copy(data[4:filterDataSize], remoteAddr[:])
	return Option{Code: OptionFilter, Data: data}
}

// NewThirdPartyOption encodes a THIRD_PARTY option carrying an internal
// host address.
func NewThirdPartyOption(internalAddr Address) Option {
	data := make([]byte, thirdPartyDataSize)
	copy(data, internalAddr[:])
	return Option{Code: OptionThirdParty, Data: data}
}

// Filter decodes the option data as a FILTER entry.
func (o Option) Filter() (Filter, error) {
	if o.Code != OptionFilter {
		return Filter{}, fmt.Errorf("pcp: option %s is not FILTER", o.Code)
	}
	if len(o.Data) != filterDataSize {
		return Filter{}, fmt.Errorf("pcp: FILTER data must be %d octets, got %d", filterDataSize, len(o.Data))
	}
	var filter Filter
	filter.RemotePort = binary.BigEndian.Uint16(o.Data[2:4])
	copy(filter.RemoteAddr[:], o.Data[4:filterDataSize])
	return filter, nil
}

// HasOption reports whether options contain code.
func HasOption(options []Option, code OptionCode) bool {
	for _, option := range options {
		if option.Code == code {
			return true
		}
	}
	return false
}

// PreferFailurePresent reports whether a PREFER_FAILURE option is present.
func PreferFailurePresent(options []Option) bool {
	return HasOption(options, OptionPreferFailure)
}

// FiltersFromOptions decodes all FILTER options in order.
func FiltersFromOptions(options []Option) ([]Filter, error) {
	var filters []Filter
	for _, option := range options {
		if option.Code != OptionFilter {
			continue
		}
		filter, err := option.Filter()
		if err != nil {
			return nil, err
		}
		filters = append(filters, filter)
	}
	return filters, nil
}

// ThirdPartyAddress returns the THIRD_PARTY address when present.
func ThirdPartyAddress(options []Option) (Address, bool, error) {
	for _, option := range options {
		if option.Code != OptionThirdParty {
			continue
		}
		if len(option.Data) != thirdPartyDataSize {
			return Address{}, false, fmt.Errorf("pcp: THIRD_PARTY data must be %d octets, got %d", thirdPartyDataSize, len(option.Data))
		}
		var address Address
		copy(address[:], option.Data)
		return address, true, nil
	}
	return Address{}, false, nil
}

func cloneOptions(options []Option) []Option {
	if options == nil {
		return nil
	}
	cloned := make([]Option, len(options))
	for i, option := range options {
		cloned[i] = option.Clone()
	}
	return cloned
}

func optionWireLength(dataLength int) int {
	return optionHeaderSize + ((dataLength + 3) &^ 3)
}
