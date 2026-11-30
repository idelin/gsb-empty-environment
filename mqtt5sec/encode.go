package mqtt5sec

// This file provides minimal MQTT 5.0 encoders so a host (and the package
// tests) can build well-formed packets without any external dependency.

func encString(s string) []byte {
	b := []byte(s)
	return append(encUint16(uint16(len(b))), b...)
}

func encBinary(b []byte) []byte {
	return append(encUint16(uint16(len(b))), b...)
}

func encUint16(v uint16) []byte {
	return []byte{byte(v >> 8), byte(v)}
}

func encUint32(v uint32) []byte {
	return []byte{byte(v >> 24), byte(v >> 16), byte(v >> 8), byte(v)}
}

func encProperty(id uint32, value any) []byte {
	idVBI, _ := EncodeVarInt(id)
	out := append([]byte(nil), idVBI...)
	switch v := value.(type) {
	case byte:
		out = append(out, v)
	case uint16:
		out = append(out, encUint16(v)...)
	case uint32:
		out = append(out, encUint32(v)...)
	case string:
		out = append(out, encString(v)...)
	case []byte:
		out = append(out, encBinary(v)...)
	case UserPair:
		out = append(out, encString(v.Key)...)
		out = append(out, encString(v.Value)...)
	}
	return out
}

func encPropertyRegion(props ...[]byte) []byte {
	var body []byte
	for _, p := range props {
		body = append(body, p...)
	}
	lenVBI, _ := EncodeVarInt(uint32(len(body)))
	return append(lenVBI, body...)
}

func encFixedHeader(pktType, flags byte, body []byte) []byte {
	rl, _ := EncodeVarInt(uint32(len(body)))
	header := []byte{(pktType << 4) | (flags & 0x0f)}
	header = append(header, rl...)
	return append(header, body...)
}

// EncodeConnect builds a CONNECT packet carrying an enhanced-authentication
// method plus optional initial authentication data.
func EncodeConnect(clientID, authMethod string, authData []byte) []byte {
	var body []byte
	body = append(body, encString("MQTT")...)
	body = append(body, 5)          // protocol level 5
	body = append(body, 0x02)       // Clean Start, no will/user/pass
	body = append(body, 0x00, 0x00) // keep alive

	var region []byte
	if authMethod != "" {
		region = append(region, encProperty(propAuthMethod, authMethod)...)
		if authData != nil {
			region = append(region, encProperty(propAuthData, authData)...)
		}
	}
	body = append(body, encPropertyRegion(region)...)
	body = append(body, encString(clientID)...)
	return encFixedHeader(TypeConnect, 0, body)
}

// EncodeAuth builds an AUTH packet with the given reason code and optional
// authentication method/data.
func EncodeAuth(reason byte, authMethod string, authData []byte) []byte {
	var body []byte
	body = append(body, reason)
	var region []byte
	if authMethod != "" {
		region = append(region, encProperty(propAuthMethod, authMethod)...)
	}
	if authData != nil {
		region = append(region, encProperty(propAuthData, authData)...)
	}
	body = append(body, encPropertyRegion(region)...)
	return encFixedHeader(TypeAuth, 0, body)
}

// EncodePublish builds a PUBLISH packet.
func EncodePublish(topic string, qos byte, packetID uint16, payload []byte) []byte {
	flags := (qos & 0x03) << 1
	var body []byte
	body = append(body, encString(topic)...)
	if qos > 0 {
		body = append(body, encUint16(packetID)...)
	}
	body = append(body, encPropertyRegion()...) // empty properties
	body = append(body, payload...)
	return encFixedHeader(TypePublish, flags, body)
}

// EncodeSubscribe builds a SUBSCRIBE packet for a single filter.
func EncodeSubscribe(packetID uint16, filter string, qos byte) []byte {
	var body []byte
	body = append(body, encUint16(packetID)...)
	body = append(body, encPropertyRegion()...) // empty properties
	body = append(body, encString(filter)...)
	body = append(body, qos&0x03)
	return encFixedHeader(TypeSubscribe, 0x02, body)
}
