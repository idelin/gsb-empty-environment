package mqtt5sec

import "fmt"

func (p *Packet) decodeConnect(body []byte, flags byte) error {
	if flags != 0 {
		return malformed("CONNECT fixed-header flags must be 0, got %#x", flags)
	}
	r := &reader{b: body}

	protoName, err := r.readString()
	if err != nil {
		return err
	}
	if protoName != "MQTT" {
		return malformed("protocol name must be \"MQTT\", got %q", protoName)
	}
	version, err := r.readByte()
	if err != nil {
		return err
	}
	if version != 5 {
		return malformed("protocol level must be 5, got %d", version)
	}
	connectFlags, err := r.readByte()
	if err != nil {
		return err
	}
	keepAlive, err := r.readUint16()
	if err != nil {
		return err
	}

	cp := &ConnectPacket{
		ProtocolName:    protoName,
		ProtocolVersion: version,
		CleanStart:      connectFlags&0x02 != 0,
		WillFlag:        connectFlags&0x04 != 0,
		WillQoS:         (connectFlags >> 3) & 0x03,
		WillRetain:      connectFlags&0x20 != 0,
		PasswordFlag:    connectFlags&0x40 != 0,
		UserNameFlag:    connectFlags&0x80 != 0,
		KeepAlive:       keepAlive,
	}
	if connectFlags&0x01 != 0 {
		return malformed("CONNECT reserved bit must be 0")
	}
	if cp.WillQoS == 3 {
		return malformed("CONNECT will QoS must be 0..2")
	}
	if !cp.WillFlag && (cp.WillQoS != 0 || cp.WillRetain) {
		return malformed("will QoS/retain set without will flag")
	}

	cp.Properties, err = decodeProperties(r, connectAllowedProperties)
	if err != nil {
		return err
	}

	// Payload: Client ID, optional will, optional username/password.
	if cp.ClientID, err = r.readString(); err != nil {
		return err
	}
	if cp.WillFlag {
		if cp.WillProperties, err = decodeProperties(r, willProperties); err != nil {
			return err
		}
		if cp.WillTopic, err = r.readString(); err != nil {
			return err
		}
		if cp.WillPayload, err = r.readBinary(); err != nil {
			return err
		}
	}
	if cp.UserNameFlag {
		if cp.Username, err = r.readString(); err != nil {
			return err
		}
	}
	if cp.PasswordFlag {
		if cp.Password, err = r.readBinary(); err != nil {
			return err
		}
	}
	if r.remaining() != 0 {
		return fmt.Errorf("%w: %d trailing CONNECT byte(s)",
			ErrRemainingLengthMismatch, r.remaining())
	}
	p.Connect = cp
	return nil
}

func (p *Packet) decodeAuth(body []byte, flags byte) error {
	if flags != 0 {
		return malformed("AUTH fixed-header flags must be 0, got %#x", flags)
	}
	if len(body) < 1 {
		return malformed("AUTH must carry a reason code")
	}
	r := &reader{b: body}
	reason, err := r.readByte()
	if err != nil {
		return err
	}
	switch reason {
	case ReasonSuccess, ReasonContinueAuth, ReasonReAuthenticate:
	default:
		return malformed("AUTH reason code %#x is not permitted in authentication exchange", reason)
	}
	props, err := decodeProperties(r, authAllowedProperties)
	if err != nil {
		return err
	}
	if r.remaining() != 0 {
		return fmt.Errorf("%w: %d trailing AUTH byte(s)",
			ErrRemainingLengthMismatch, r.remaining())
	}
	p.Auth = &AuthPacket{ReasonCode: reason, Properties: props}
	return nil
}

func (p *Packet) decodePublish(body []byte, flags byte) error {
	r := &reader{b: body}
	topic, err := r.readString()
	if err != nil {
		return err
	}
	if err := ValidateTopicName(topic); err != nil {
		return err
	}
	pp := &PublishPacket{
		Dup:       flags&0x08 != 0,
		QoS:       (flags >> 1) & 0x03,
		Retain:    flags&0x01 != 0,
		TopicName: topic,
	}
	if pp.QoS == 3 {
		return malformed("PUBLISH QoS must be 0..2")
	}
	if pp.QoS > 0 {
		pp.PacketID, err = r.readUint16()
		if err != nil {
			return err
		}
		if pp.PacketID == 0 {
			return malformed("PUBLISH packet identifier must be non-zero for QoS > 0")
		}
	} else if pp.Dup {
		return malformed("DUP must be 0 for QoS 0 PUBLISH")
	}
	pp.Properties, err = decodeProperties(r, publishAllowedProperties)
	if err != nil {
		return err
	}
	pp.Payload = append([]byte(nil), body[r.pos:]...)
	p.Publish = pp
	return nil
}

func (p *Packet) decodeSubscribe(body []byte, flags byte) error {
	if flags != 0x02 {
		return malformed("SUBSCRIBE fixed-header flags must be 0b0010, got %#x", flags)
	}
	r := &reader{b: body}
	packetID, err := r.readUint16()
	if err != nil {
		return err
	}
	if packetID == 0 {
		return malformed("SUBSCRIBE packet identifier must be non-zero")
	}
	props, err := decodeProperties(r, subscribeAllowedProperties)
	if err != nil {
		return err
	}
	sp := &SubscribePacket{PacketID: packetID, Properties: props}
	if r.remaining() == 0 {
		return malformed("SUBSCRIBE must contain at least one subscription")
	}

	for r.remaining() > 0 {
		filter, err := r.readString()
		if err != nil {
			return err
		}
		if err := ValidateTopicFilter(filter); err != nil {
			return err
		}
		opts, err := r.readByte()
		if err != nil {
			return err
		}
		sub := Subscription{
			TopicFilter:       filter,
			QoS:               opts & 0x03,
			NoLocal:           opts&0x04 != 0,
			RetainAsPublished: opts&0x08 != 0,
			RetainHandling:    (opts >> 4) & 0x03,
		}
		if sub.QoS == 3 {
			return malformed("subscription QoS must be 0..2")
		}
		if opts&0xc0 != 0 {
			return malformed("subscription option reserved bits must be 0")
		}
		sp.Subscriptions = append(sp.Subscriptions, sub)
	}
	p.Subscribe = sp
	return nil
}
