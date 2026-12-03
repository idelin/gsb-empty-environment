package happyeyeballs

import (
	"context"
	"fmt"
	"net"
	"strconv"
	"time"
)

// Engine is the injectable Happy Eyeballs v2 scheduling engine. A zero
// Engine is not usable; construct one with New.
type Engine struct {
	cfg Config
}

// New creates an Engine with default parameters overridden by opts.
func New(opts ...Option) *Engine {
	cfg := defaultConfig()
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}
	cfg.normalize()
	return &Engine{cfg: cfg}
}

// Config returns the normalized configuration in effect.
func (e *Engine) Config() Config { return e.cfg }

// defaultEngine backs the package-level DialContext convenience function.
var defaultEngine = New()

// DialContext dials address (a "host:port" literal) using the default engine
// with standard-library resolver and dialer. See Engine.DialContext.
func DialContext(ctx context.Context, network, address string) (net.Conn, error) {
	return defaultEngine.DialContext(ctx, network, address)
}

// DialContext resolves the host:port address and runs the Happy Eyeballs
// race. An empty network defaults to "tcp".
func (e *Engine) DialContext(ctx context.Context, network, address string) (net.Conn, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	if network == "" {
		network = "tcp"
	}
	host, portText, err := net.SplitHostPort(address)
	if err != nil {
		return nil, fmt.Errorf("happyeyeballs: invalid dial address %q: %w", address, err)
	}
	port, err := strconv.Atoi(portText)
	if err != nil || port < 0 || port > 65535 {
		return nil, fmt.Errorf("happyeyeballs: invalid port %q in address %q", portText, address)
	}
	return e.Dial(ctx, network, host, port)
}

// Dial resolves host on port and races the ordered candidates.
func (e *Engine) Dial(ctx context.Context, network, host string, port int) (net.Conn, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	if network == "" {
		network = "tcp"
	}
	candidates, err := e.resolveEndpoints(ctx, host, port)
	if err != nil {
		return nil, err
	}
	return e.race(ctx, network, host, candidates)
}

// dialResult is the outcome of one candidate attempt.
type dialResult struct {
	index int
	conn  net.Conn
	err   error
}

// race runs the RFC 8305 staggered connection contest over the ordered
// candidates.
//
// Candidate 0 starts immediately. A timer of AttemptDelay launches the next
// candidate; a fast-failing attempt (ECONNREFUSED by default) launches the
// next candidate right away. The first successful connection wins: the
// derived context is canceled and the returned-channel signal makes every
// losing attempt close any handle it eventually produced.
func (e *Engine) race(parent context.Context, network, host string, candidates []Address) (net.Conn, error) {
	total := len(candidates)

	raceCtx, cancelRace := context.WithCancel(parent)
	defer cancelRace()

	// returned is closed when race returns; attempt goroutines blocked on
	// result handoff use it to self-reclaim their connection handles.
	returned := make(chan struct{})
	defer close(returned)

	// Unbuffered so each result is handed off synchronously and a late
	// loser observes `returned` instead of parking in a buffer.
	results := make(chan dialResult)

	launch := func(index int) {
		candidate := candidates[index]
		go func() {
			conn, err := e.cfg.Dialer.DialContext(raceCtx, network, candidate.NetworkAddress())
			result := dialResult{index: index, conn: conn, err: err}
			select {
			case results <- result:
				// The coordinator consumed the outcome.
			case <-returned:
				// The race already decided: release any handle this attempt
				// produced so no socket/FD leaks.
				if conn != nil {
					_ = conn.Close()
				}
			}
		}()
	}

	launch(0)
	launched := 1
	completed := 0
	attemptsByIndex := make([]AttemptError, total)

	var stagger *time.Timer
	if total > 1 {
		stagger = time.NewTimer(e.cfg.AttemptDelay)
		defer stagger.Stop()
	}

	// stopAndDrain resets the stagger timer to a fresh full interval.
	resetStagger := func() {
		if stagger == nil {
			return
		}
		if !stagger.Stop() {
			select {
			case <-stagger.C:
			default:
			}
		}
		stagger.Reset(e.cfg.AttemptDelay)
	}

	for {
		var timerCh <-chan time.Time
		if stagger != nil {
			timerCh = stagger.C
		}

		select {
		case <-raceCtx.Done():
			// Parent canceled or the race is being torn down; defers cancel
			// in-flight dials and reclaim handles.
			return nil, raceCtx.Err()

		case <-timerCh:
			if launched < total {
				launch(launched)
				launched++
			}
			if launched < total {
				// Fixed interval between launch instants.
				stagger.Reset(e.cfg.AttemptDelay)
			} else {
				stagger.Stop()
			}

		case result := <-results:
			completed++
			if result.err == nil {
				return result.conn, nil
			}
			// A dialer that returns both a connection and an error must not
			// leak the connection.
			if result.conn != nil {
				_ = result.conn.Close()
			}
			attemptsByIndex[result.index] = AttemptError{
				Index:   result.index,
				Address: candidates[result.index],
				Err:     result.err,
			}

			// Explicit immediate failure: advance without waiting out the
			// stagger interval.
			if e.cfg.FastFail != nil && e.cfg.FastFail(result.err) && launched < total {
				resetStagger()
				launch(launched)
				launched++
				if launched < total {
					stagger.Reset(e.cfg.AttemptDelay)
				} else {
					stagger.Stop()
				}
			}

			if launched == total && completed == total {
				return nil, &DialError{Network: network, Host: host, Attempts: attemptsByIndex}
			}
		}
	}
}
