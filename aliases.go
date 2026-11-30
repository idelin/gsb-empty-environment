package dnssec

// DecodeDomainName is an alias for DecodeName.
func DecodeDomainName(packet []byte, offset int) (string, int, error) {
	return DecodeName(packet, offset)
}

// EncodeDomainName is an alias for EncodeName.
func EncodeDomainName(name string) ([]byte, error) { return EncodeName(name) }

// ParseDNSMessage is an alias for ParseMessage.
func ParseDNSMessage(packet []byte) (*Message, error) { return ParseMessage(packet) }

// PackDNSMessage is an alias for PackMessage.
func PackDNSMessage(m *Message) ([]byte, error) { return PackMessage(m) }
