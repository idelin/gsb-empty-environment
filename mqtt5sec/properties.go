package mqtt5sec

// MQTT 5.0 property identifiers (section 2.2.2.2).
const (
	propPayloadFormat        uint32 = 1
	propMessageExpiry        uint32 = 2
	propContentType          uint32 = 3
	propResponseTopic        uint32 = 8
	propCorrelationData      uint32 = 9
	propSubscriptionID       uint32 = 11
	propSessionExpiry        uint32 = 17
	propAssignedClientID     uint32 = 18
	propServerKeepAlive      uint32 = 19
	propAuthMethod           uint32 = 21
	propAuthData             uint32 = 22
	propRequestProblemInfo   uint32 = 23
	propWillDelay            uint32 = 24
	propRequestResponseInfo  uint32 = 25
	propResponseInfo         uint32 = 26
	propServerReference      uint32 = 28
	propReasonString         uint32 = 31
	propReceiveMaximum       uint32 = 33
	propTopicAliasMaximum    uint32 = 34
	propTopicAlias           uint32 = 35
	propMaximumQoS           uint32 = 36
	propRetainAvailable      uint32 = 37
	propUserProperty         uint32 = 38
	propMaximumPacketSize    uint32 = 39
	propWildcardSubAvailable uint32 = 40
	propSubIDAvailable       uint32 = 41
	propSharedSubAvailable   uint32 = 42
)

// Property value shape.
const (
	kindByte uint8 = iota
	kindUint16
	kindUint32
	kindVarInt
	kindString
	kindStringPair
	kindBinary
)

// Property is one decoded property. Value is one of byte, uint16, uint32,
// string, []byte, or UserPair.
type Property struct {
	ID    uint32
	Kind  uint8
	Value any
}

// UserPair is one User Property key/value entry.
type UserPair struct {
	Key   string
	Value string
}

// Properties holds the decoded property region. Auth-related convenience
// fields are pre-populated; All contains every property in wire order.
type Properties struct {
	All []Property

	AuthenticationMethod string
	AuthenticationData   []byte
	SessionExpiry        *uint32
	ReceiveMaximum       *uint16
	MaximumPacketSize    *uint32
	TopicAlias           *uint16
	ContentType          string
	ResponseTopic        string
	CorrelationData      []byte
	ReasonString         string
	WillDelayInterval    *uint32
	SubscriptionID       []uint32
	UserProperties       []UserPair
}

func (p *Properties) get(id uint32) *Property {
	for i := range p.All {
		if p.All[i].ID == id {
			return &p.All[i]
		}
	}
	return nil
}

// String returns the string value of a single-valued property, or "" absent.
func (p *Properties) String(id uint32) string {
	if pr := p.get(id); pr != nil {
		if s, ok := pr.Value.(string); ok {
			return s
		}
	}
	return ""
}

// Bytes returns the binary value of a single-valued property, or nil absent.
func (p *Properties) Bytes(id uint32) []byte {
	if pr := p.get(id); pr != nil {
		if b, ok := pr.Value.([]byte); ok {
			return b
		}
	}
	return nil
}

// Uint32 returns an integer property value and whether it was present.
func (p *Properties) Uint32(id uint32) (uint32, bool) {
	if pr := p.get(id); pr != nil {
		switch v := pr.Value.(type) {
		case byte:
			return uint32(v), true
		case uint16:
			return uint32(v), true
		case uint32:
			return v, true
		}
	}
	return 0, false
}

// propertySpec describes a known property.
type propertySpec struct {
	kind     uint8
	repeated bool
}

var propertyTable = map[uint32]propertySpec{
	propPayloadFormat:        {kindByte, false},
	propMessageExpiry:        {kindUint32, false},
	propContentType:          {kindString, false},
	propResponseTopic:        {kindString, false},
	propCorrelationData:      {kindBinary, false},
	propSubscriptionID:       {kindVarInt, true},
	propSessionExpiry:        {kindUint32, false},
	propAssignedClientID:     {kindString, false},
	propServerKeepAlive:      {kindUint16, false},
	propAuthMethod:           {kindString, false},
	propAuthData:             {kindBinary, false},
	propRequestProblemInfo:   {kindByte, false},
	propWillDelay:            {kindUint32, false},
	propRequestResponseInfo:  {kindByte, false},
	propResponseInfo:         {kindString, false},
	propServerReference:      {kindString, false},
	propReasonString:         {kindString, false},
	propReceiveMaximum:       {kindUint16, false},
	propTopicAliasMaximum:    {kindUint16, false},
	propTopicAlias:           {kindUint16, false},
	propMaximumQoS:           {kindByte, false},
	propRetainAvailable:      {kindByte, false},
	propUserProperty:         {kindStringPair, true},
	propMaximumPacketSize:    {kindUint32, false},
	propWildcardSubAvailable: {kindByte, false},
	propSubIDAvailable:       {kindByte, false},
	propSharedSubAvailable:   {kindByte, false},
}

// allowed-property whitelists per packet type.
var (
	connectAllowedProperties = map[uint32]bool{
		propSessionExpiry: true, propReceiveMaximum: true,
		propMaximumPacketSize: true, propTopicAliasMaximum: true,
		propRequestResponseInfo: true, propRequestProblemInfo: true,
		propUserProperty: true, propAuthMethod: true, propAuthData: true,
		propWillDelay: true,
	}
	willProperties = map[uint32]bool{
		propWillDelay: true, propPayloadFormat: true, propMessageExpiry: true,
		propContentType: true, propResponseTopic: true,
		propCorrelationData: true, propUserProperty: true,
	}
	authAllowedProperties = map[uint32]bool{
		propAuthMethod: true, propAuthData: true, propReasonString: true,
		propUserProperty: true,
	}
	publishAllowedProperties = map[uint32]bool{
		propPayloadFormat: true, propMessageExpiry: true, propContentType: true,
		propResponseTopic: true, propCorrelationData: true,
		propSubscriptionID: true, propTopicAlias: true,
		propUserProperty: true,
	}
	subscribeAllowedProperties = map[uint32]bool{
		propSubscriptionID: true, propUserProperty: true,
	}
)

// decodeProperties reads a length-prefixed MQTT property region. A zero
// length means no properties. allowed is the whitelist for this packet type.
func decodeProperties(r *reader, allowed map[uint32]bool) (*Properties, error) {
	regionLen, err := r.readVarInt()
	if err != nil {
		return nil, err
	}
	if r.remaining() < int(regionLen) {
		return nil, malformed("property region length %d crosses packet boundary", regionLen)
	}
	end := r.pos + int(regionLen)
	props := &Properties{}

	for r.pos < end {
		id, err := r.readVarInt()
		if err != nil {
			return nil, err
		}
		spec, known := propertyTable[id]
		if !known {
			return nil, malformed("unknown property identifier %d", id)
		}
		if !allowed[id] {
			return nil, malformed("property %d not allowed on this packet type", id)
		}
		if !spec.repeated && props.get(id) != nil {
			return nil, malformed("property %d must appear at most once", id)
		}

		pr := Property{ID: id, Kind: spec.kind}
		switch spec.kind {
		case kindByte:
			pr.Value, err = r.readByte()
		case kindUint16:
			pr.Value, err = r.readUint16()
		case kindUint32:
			v, e := r.readUint32()
			pr.Value, err = v, e
		case kindVarInt:
			pr.Value, err = r.readVarInt()
		case kindString:
			pr.Value, err = r.readString()
		case kindBinary:
			pr.Value, err = r.readBinary()
		case kindStringPair:
			var k, v string
			if k, err = r.readString(); err == nil {
				v, err = r.readString()
			}
			pr.Value = UserPair{Key: k, Value: v}
		default:
			return nil, malformed("unsupported property kind %d", spec.kind)
		}
		if err != nil {
			return nil, err
		}
		props.All = append(props.All, pr)
		if err := props.stash(pr); err != nil {
			return nil, err
		}
	}
	if r.pos != end {
		return nil, malformed("property region overrun")
	}
	return props, nil
}

func (r *reader) readVarInt() (uint32, error) {
	v, n, err := DecodeVarInt(r.b[r.pos:])
	if err != nil {
		return 0, err
	}
	r.pos += n
	return v, nil
}

func (r *reader) readUint32() (uint32, error) {
	if r.remaining() < 4 {
		return 0, malformed("uint32 crosses packet boundary")
	}
	v := uint32(r.b[r.pos])<<24 | uint32(r.b[r.pos+1])<<16 |
		uint32(r.b[r.pos+2])<<8 | uint32(r.b[r.pos+3])
	r.pos += 4
	return v, nil
}

func (p *Properties) stash(pr Property) error {
	switch pr.ID {
	case propAuthMethod:
		p.AuthenticationMethod = pr.Value.(string)
	case propAuthData:
		p.AuthenticationData = pr.Value.([]byte)
	case propSessionExpiry:
		v := pr.Value.(uint32)
		p.SessionExpiry = &v
	case propReceiveMaximum:
		v := pr.Value.(uint16)
		p.ReceiveMaximum = &v
	case propMaximumPacketSize:
		v := pr.Value.(uint32)
		p.MaximumPacketSize = &v
	case propTopicAlias:
		v := pr.Value.(uint16)
		p.TopicAlias = &v
	case propContentType:
		p.ContentType = pr.Value.(string)
	case propResponseTopic:
		p.ResponseTopic = pr.Value.(string)
	case propCorrelationData:
		p.CorrelationData = pr.Value.([]byte)
	case propReasonString:
		p.ReasonString = pr.Value.(string)
	case propWillDelay:
		v := pr.Value.(uint32)
		p.WillDelayInterval = &v
	case propSubscriptionID:
		p.SubscriptionID = append(p.SubscriptionID, pr.Value.(uint32))
	case propUserProperty:
		p.UserProperties = append(p.UserProperties, pr.Value.(UserPair))
	}
	return nil
}
