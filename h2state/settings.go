package h2state

const (
	SettingHeaderTableSize      uint16 = 0x1
	SettingEnablePush           uint16 = 0x2
	SettingMaxConcurrentStreams uint16 = 0x3
	SettingInitialWindowSize    uint16 = 0x4
	SettingMaxFrameSize         uint16 = 0x5
	SettingMaxHeaderListSize    uint16 = 0x6
)

type Setting struct {
	ID    uint16
	Value uint32
}

// Settings holds the values most recently acknowledged by the peer. They govern
// frames that this endpoint is allowed to send.
type Settings struct {
	HeaderTableSize      uint32
	EnablePush           bool
	MaxConcurrentStreams uint32
	InitialWindowSize    uint32
	MaxFrameSize         uint32
	MaxHeaderListSize    uint32
}

func DefaultSettings() Settings {
	return Settings{
		HeaderTableSize:      4096,
		EnablePush:           true,
		MaxConcurrentStreams: 100,
		InitialWindowSize:    DefaultWindowSize,
		MaxFrameSize:         DefaultFrameSize,
		MaxHeaderListSize:    0,
	}
}

// validateSetting checks one setting value against the bounds of RFC 9113 6.5.2.
// An out-of-range value must be treated as a FRAME_SIZE_ERROR (max frame size)
// or PROTOCOL_ERROR connection error.
func validateSetting(s Setting) ErrorCode {
	switch s.ID {
	case SettingInitialWindowSize:
		if s.Value > uint32(MaxWindowSize) {
			return ErrCodeFlowControl
		}
	case SettingMaxFrameSize:
		if s.Value < DefaultFrameSize || s.Value > MaxFrameSizeUpperBound {
			return ErrCodeFrameSize
		}
	case SettingEnablePush:
		if s.Value > 1 {
			return ErrCodeProtocol
		}
	}
	return ErrCodeNoError
}

func (s *Settings) apply(id uint16, value uint32) {
	switch id {
	case SettingHeaderTableSize:
		s.HeaderTableSize = value
	case SettingEnablePush:
		s.EnablePush = value != 0
	case SettingMaxConcurrentStreams:
		s.MaxConcurrentStreams = value
	case SettingInitialWindowSize:
		s.InitialWindowSize = value
	case SettingMaxFrameSize:
		s.MaxFrameSize = value
	case SettingMaxHeaderListSize:
		s.MaxHeaderListSize = value
	}
}
