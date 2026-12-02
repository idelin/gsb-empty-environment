package msrp

import (
	"errors"
	"io"
)

// MessageHandler receives reassembled complete messages from a Relay stream.
// A non-nil error aborts ProcessStream and is returned to the caller.
type MessageHandler func(message *Message) error

// TerminalHandler observes reassembly terminal events (abort, conflict,
// quota, blacklist, finalized) for a decoded frame. It must not block.
type TerminalHandler func(connID string, frame *Frame, err error)

// StreamReport summarizes one ProcessStream run.
type StreamReport struct {
	// Frames is the number of decoded frames.
	Frames int
	// Messages is the number of fully reassembled messages delivered.
	Messages int
	// TerminalEvents is the number of reassembly errors/terminal events.
	TerminalEvents int
}

// Relay is the gateway-facing orchestrator that wires a streaming Decoder,
// a SessionRegistry and a Reassembler together for one authenticated
// connection byte stream.
type Relay struct {
	// Registry authorizes (connID, To-Path, From-Path). May be nil to
	// disable path authorization (not recommended for production).
	Registry *SessionRegistry
	// DecoderOptions controls frame parsing limits.
	DecoderOptions Options
	// ReassemblerConfig controls quotas and concurrency.
	ReassemblerConfig Config
	// Reassembler is the state machine used by ProcessStream. It is created
	// by NewRelay; callers may replace it before processing.
	Reassembler *Reassembler
	// OnTerminal, when set, is invoked for every reassembly terminal event.
	OnTerminal TerminalHandler
}

// NewRelay constructs a Relay with the given registry and limits.
func NewRelay(registry *SessionRegistry, decoderOpts Options, reasmCfg Config) *Relay {
	reasm := NewReassembler(reasmCfg)
	reasm.SetRegistry(registry)
	return &Relay{
		Registry:          registry,
		DecoderOptions:    decoderOpts,
		ReassemblerConfig: reasmCfg,
		Reassembler:       reasm,
	}
}

// BindConnection registers an authenticated connection binding on the relay's
// registry. It returns an error if no registry is configured.
func (rl *Relay) BindConnection(binding *ConnectionBinding) error {
	if rl.Registry == nil {
		return errors.New("msrp: relay has no SessionRegistry configured")
	}
	return rl.Registry.Bind(binding)
}

// ProcessStream decodes the MSRP byte stream r attributed to connID,
// authorizes every frame against the registry and feeds chunks to the
// reassembler. Complete messages are passed to emit.
//
// A decoder *Violation is fatal to the stream and returned immediately (the
// caller should close the connection). Reassembly terminal events are
// counted and reported via OnTerminal; processing continues so independent
// messages multiplexed on the same connection are not lost.
func (rl *Relay) ProcessStream(connID string, r io.Reader, emit MessageHandler) (StreamReport, error) {
	decoder := NewDecoder(r, rl.DecoderOptions)
	report := StreamReport{}

	for {
		frame, err := decoder.Next()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return report, err
		}
		report.Frames++

		message, aerr := rl.Reassembler.Accept(connID, frame)
		if aerr != nil {
			report.TerminalEvents++
			if rl.OnTerminal != nil {
				rl.OnTerminal(connID, frame, aerr)
			}
			continue
		}
		if message != nil {
			report.Messages++
			if emit != nil {
				if herr := emit(message); herr != nil {
					return report, herr
				}
			}
		}
	}
	return report, nil
}
