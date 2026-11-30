package qos2

// QoS is an MQTT quality-of-service level.
type QoS byte

const (
	QoS0 QoS = 0
	QoS1 QoS = 1
	QoS2 QoS = 2
)

func (q QoS) String() string {
	switch q {
	case QoS0:
		return "QoS 0"
	case QoS1:
		return "QoS 1"
	case QoS2:
		return "QoS 2"
	default:
		return "invalid QoS"
	}
}

func (q QoS) valid() bool { return q <= QoS2 }

// Message is an application message carried by PUBLISH.
type Message struct {
	Topic   string `json:"topic"`
	Payload []byte `json:"payload,omitempty"`
	QoS     QoS    `json:"qos"`
	Retain  bool   `json:"retain,omitempty"`
}

// Clone returns a deep copy of the message.
func (m Message) Clone() Message {
	if m.Payload != nil {
		m.Payload = append([]byte(nil), m.Payload...)
	}
	return m
}

func cloneMessage(m Message) Message { return m.Clone() }
