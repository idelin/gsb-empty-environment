package syslog

// DefaultMaxMessageSize bounds one RFC 5424 message payload. The decoder never
// retains a whole multi-frame stream and its live buffers scale with this cap.
const DefaultMaxMessageSize = 1 << 20

// Options configures a streaming decoder.
type Options struct {
	MaxMessageSize int
}

// Option changes decoder options.
type Option func(*Options)

// WithMaxMessageSize limits the accepted RFC 5424 message payload size.
// Non-positive values retain the default.
func WithMaxMessageSize(size int) Option {
	return func(options *Options) {
		if size > 0 {
			options.MaxMessageSize = size
		}
	}
}

// WithMaxFrameSize is an alias for WithMaxMessageSize.
func WithMaxFrameSize(size int) Option {
	return WithMaxMessageSize(size)
}

func normalizeOptions(options []Option) Options {
	normalized := Options{MaxMessageSize: DefaultMaxMessageSize}
	for _, option := range options {
		if option != nil {
			option(&normalized)
		}
	}
	if normalized.MaxMessageSize <= 0 {
		normalized.MaxMessageSize = DefaultMaxMessageSize
	}
	return normalized
}
