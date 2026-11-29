package dhcpv6

import (
	"encoding/binary"
	"fmt"
	"net/netip"
)

type IAAddress struct {
	Address           netip.Addr
	PreferredLifetime uint32
	ValidLifetime     uint32
	Options           Options
}

func NewIAAddress(address netip.Addr, preferred, valid uint32) IAAddress {
	return IAAddress{Address: address, PreferredLifetime: preferred, ValidLifetime: valid}
}

func EncodeIAAddr(address IAAddress) (Option, error) {
	if err := ValidateLifetimes(address.PreferredLifetime, address.ValidLifetime, 0, 0); err != nil {
		return Option{}, err
	}
	if !address.Address.IsValid() || !address.Address.Is6() {
		return Option{}, fmt.Errorf("%w: %s", ErrInvalidAddress, address.Address)
	}
	extra, err := address.Options.MarshalBinary()
	if err != nil {
		return Option{}, err
	}
	ip := address.Address.As16()
	data := make([]byte, 24, 24+len(extra))
	copy(data[0:16], ip[:])
	binary.BigEndian.PutUint32(data[16:20], address.PreferredLifetime)
	binary.BigEndian.PutUint32(data[20:24], address.ValidLifetime)
	data = append(data, extra...)
	return NewOption(OptionIAAddr, data), nil
}

func DecodeIAAddr(data []byte) (IAAddress, error) {
	if len(data) < 24 {
		return IAAddress{}, fmt.Errorf("%w: truncated IAADDR option", ErrInvalidOption)
	}
	var raw [16]byte
	copy(raw[:], data[0:16])
	address := netip.AddrFrom16(raw)
	if !address.Is6() {
		return IAAddress{}, fmt.Errorf("%w: IAADDR is not IPv6", ErrInvalidAddress)
	}
	options, err := ParseOptions(data[24:])
	if err != nil {
		return IAAddress{}, err
	}
	result := IAAddress{
		Address:           address,
		PreferredLifetime: binary.BigEndian.Uint32(data[16:20]),
		ValidLifetime:     binary.BigEndian.Uint32(data[20:24]),
		Options:           options,
	}
	if err := ValidateLifetimes(result.PreferredLifetime, result.ValidLifetime, 0, 0); err != nil {
		return IAAddress{}, err
	}
	return result, nil
}

func DecodeIAAddrOption(option Option) (IAAddress, error) {
	if option.Code != OptionIAAddr {
		return IAAddress{}, fmt.Errorf("%w: expected IAADDR, got %s", ErrInvalidOption, option.Code)
	}
	return DecodeIAAddr(option.Data)
}

type IAPrefix struct {
	Prefix            netip.Prefix
	PreferredLifetime uint32
	ValidLifetime     uint32
	Options           Options
}

func NewIAPrefix(prefix netip.Prefix, preferred, valid uint32) IAPrefix {
	return IAPrefix{Prefix: prefix, PreferredLifetime: preferred, ValidLifetime: valid}
}

func EncodeIAPrefix(prefix IAPrefix) (Option, error) {
	if err := ValidateLifetimes(prefix.PreferredLifetime, prefix.ValidLifetime, 0, 0); err != nil {
		return Option{}, err
	}
	if !prefix.Prefix.IsValid() || !prefix.Prefix.Addr().Is6() || prefix.Prefix.Bits() < 0 || prefix.Prefix.Bits() > 128 {
		return Option{}, fmt.Errorf("%w: %s", ErrInvalidPrefix, prefix.Prefix)
	}
	extra, err := prefix.Options.MarshalBinary()
	if err != nil {
		return Option{}, err
	}
	ip := prefix.Prefix.Masked().Addr().As16()
	data := make([]byte, 25, 25+len(extra))
	binary.BigEndian.PutUint32(data[0:4], prefix.PreferredLifetime)
	binary.BigEndian.PutUint32(data[4:8], prefix.ValidLifetime)
	data[8] = byte(prefix.Prefix.Bits())
	copy(data[9:25], ip[:])
	data = append(data, extra...)
	return NewOption(OptionIAPrefix, data), nil
}

func DecodeIAPrefix(data []byte) (IAPrefix, error) {
	if len(data) < 25 {
		return IAPrefix{}, fmt.Errorf("%w: truncated IAPREFIX option", ErrInvalidOption)
	}
	bits := int(data[8])
	if bits > 128 {
		return IAPrefix{}, fmt.Errorf("%w: prefix length %d", ErrInvalidPrefix, bits)
	}
	var raw [16]byte
	copy(raw[:], data[9:25])
	address := netip.AddrFrom16(raw)
	if !address.Is6() {
		return IAPrefix{}, fmt.Errorf("%w: IAPREFIX is not IPv6", ErrInvalidPrefix)
	}
	options, err := ParseOptions(data[25:])
	if err != nil {
		return IAPrefix{}, err
	}
	result := IAPrefix{
		Prefix:            netip.PrefixFrom(address, bits),
		PreferredLifetime: binary.BigEndian.Uint32(data[0:4]),
		ValidLifetime:     binary.BigEndian.Uint32(data[4:8]),
		Options:           options,
	}
	if err := ValidateLifetimes(result.PreferredLifetime, result.ValidLifetime, 0, 0); err != nil {
		return IAPrefix{}, err
	}
	return result, nil
}

func DecodeIAPrefixOption(option Option) (IAPrefix, error) {
	if option.Code != OptionIAPrefix {
		return IAPrefix{}, fmt.Errorf("%w: expected IAPREFIX, got %s", ErrInvalidOption, option.Code)
	}
	return DecodeIAPrefix(option.Data)
}

type IANA struct {
	IAID      uint32
	T1        uint32
	T2        uint32
	Addresses []IAAddress
	Status    *Status
	Options   Options
}

func EncodeIANA(ia IANA) (Option, error) {
	preferred := uint32(0)
	valid := uint32(0)
	if len(ia.Addresses) > 0 {
		preferred = ia.Addresses[0].PreferredLifetime
		valid = ia.Addresses[0].ValidLifetime
		for _, address := range ia.Addresses[1:] {
			if address.PreferredLifetime < preferred {
				preferred = address.PreferredLifetime
			}
			if address.ValidLifetime < valid {
				valid = address.ValidLifetime
			}
		}
	}
	if err := ValidateLifetimes(preferred, valid, ia.T1, ia.T2); err != nil {
		return Option{}, err
	}
	data := make([]byte, 12)
	binary.BigEndian.PutUint32(data[0:4], ia.IAID)
	binary.BigEndian.PutUint32(data[4:8], ia.T1)
	binary.BigEndian.PutUint32(data[8:12], ia.T2)
	for _, address := range ia.Addresses {
		option, err := EncodeIAAddr(address)
		if err != nil {
			return Option{}, err
		}
		data = append(data, encodeOptionUnchecked(option)...)
	}
	if ia.Status != nil {
		data = append(data, encodeOptionUnchecked(NewStatusOption(*ia.Status))...)
	}
	extra, err := ia.Options.MarshalBinary()
	if err != nil {
		return Option{}, err
	}
	data = append(data, extra...)
	return NewOption(OptionIANA, data), nil
}

func DecodeIANA(data []byte) (IANA, error) {
	if len(data) < 12 {
		return IANA{}, fmt.Errorf("%w: truncated IA_NA option", ErrInvalidOption)
	}
	result := IANA{
		IAID: binary.BigEndian.Uint32(data[0:4]),
		T1:   binary.BigEndian.Uint32(data[4:8]),
		T2:   binary.BigEndian.Uint32(data[8:12]),
	}
	options, err := ParseOptions(data[12:])
	if err != nil {
		return IANA{}, err
	}
	for _, option := range options {
		switch option.Code {
		case OptionIAAddr:
			address, err := DecodeIAAddr(option.Data)
			if err != nil {
				return IANA{}, err
			}
			result.Addresses = append(result.Addresses, address)
		case OptionStatusCode:
			if result.Status != nil {
				return IANA{}, fmt.Errorf("%w: duplicate status in IA_NA", ErrInvalidOption)
			}
			status, err := ParseStatus(option.Data)
			if err != nil {
				return IANA{}, err
			}
			result.Status = &status
		default:
			result.Options = append(result.Options, option)
		}
	}
	return result, nil
}

func DecodeIANAOption(option Option) (IANA, error) {
	if option.Code != OptionIANA {
		return IANA{}, fmt.Errorf("%w: expected IA_NA, got %s", ErrInvalidOption, option.Code)
	}
	return DecodeIANA(option.Data)
}

type IAPD struct {
	IAID     uint32
	T1       uint32
	T2       uint32
	Prefixes []IAPrefix
	Status   *Status
	Options  Options
}

func EncodeIAPD(ia IAPD) (Option, error) {
	preferred := uint32(0)
	valid := uint32(0)
	if len(ia.Prefixes) > 0 {
		preferred = ia.Prefixes[0].PreferredLifetime
		valid = ia.Prefixes[0].ValidLifetime
		for _, prefix := range ia.Prefixes[1:] {
			if prefix.PreferredLifetime < preferred {
				preferred = prefix.PreferredLifetime
			}
			if prefix.ValidLifetime < valid {
				valid = prefix.ValidLifetime
			}
		}
	}
	if err := ValidateLifetimes(preferred, valid, ia.T1, ia.T2); err != nil {
		return Option{}, err
	}
	data := make([]byte, 12)
	binary.BigEndian.PutUint32(data[0:4], ia.IAID)
	binary.BigEndian.PutUint32(data[4:8], ia.T1)
	binary.BigEndian.PutUint32(data[8:12], ia.T2)
	for _, prefix := range ia.Prefixes {
		option, err := EncodeIAPrefix(prefix)
		if err != nil {
			return Option{}, err
		}
		data = append(data, encodeOptionUnchecked(option)...)
	}
	if ia.Status != nil {
		data = append(data, encodeOptionUnchecked(NewStatusOption(*ia.Status))...)
	}
	extra, err := ia.Options.MarshalBinary()
	if err != nil {
		return Option{}, err
	}
	data = append(data, extra...)
	return NewOption(OptionIAPD, data), nil
}

func DecodeIAPD(data []byte) (IAPD, error) {
	if len(data) < 12 {
		return IAPD{}, fmt.Errorf("%w: truncated IA_PD option", ErrInvalidOption)
	}
	result := IAPD{
		IAID: binary.BigEndian.Uint32(data[0:4]),
		T1:   binary.BigEndian.Uint32(data[4:8]),
		T2:   binary.BigEndian.Uint32(data[8:12]),
	}
	options, err := ParseOptions(data[12:])
	if err != nil {
		return IAPD{}, err
	}
	for _, option := range options {
		switch option.Code {
		case OptionIAPrefix:
			prefix, err := DecodeIAPrefix(option.Data)
			if err != nil {
				return IAPD{}, err
			}
			result.Prefixes = append(result.Prefixes, prefix)
		case OptionStatusCode:
			if result.Status != nil {
				return IAPD{}, fmt.Errorf("%w: duplicate status in IA_PD", ErrInvalidOption)
			}
			status, err := ParseStatus(option.Data)
			if err != nil {
				return IAPD{}, err
			}
			result.Status = &status
		default:
			result.Options = append(result.Options, option)
		}
	}
	return result, nil
}

func DecodeIAPDOption(option Option) (IAPD, error) {
	if option.Code != OptionIAPD {
		return IAPD{}, fmt.Errorf("%w: expected IA_PD, got %s", ErrInvalidOption, option.Code)
	}
	return DecodeIAPD(option.Data)
}

func encodeOptionUnchecked(option Option) []byte {
	data, _ := option.MarshalBinary()
	return data
}
