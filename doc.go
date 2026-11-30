// Package h2flow provides HTTP/2 transport-flow primitives for a multiplexed
// RPC stack. It has no dependencies outside the Go standard library.
//
// The package covers four related concerns:
//
//   - SendFlowController enforces the connection and stream send windows. A
//     DATA frame is limited by min(connection window, stream window,
//     SETTINGS_MAX_FRAME_SIZE). SETTINGS_INITIAL_WINDOW_SIZE changes are
//     applied retroactively with delta = new - old, including legal negative
//     stream windows. Windows above 2^31-1 produce FLOW_CONTROL_ERROR.
//
//   - ReceiveFlowController separates received-but-unconsumed bytes from
//     consumed quota awaiting return (pendingUpdate). It emits batched
//     WINDOW_UPDATE frames at a configurable threshold and rejects DATA that
//     overruns either receive window.
//
//   - BDPEstimator samples DATA throughput during PING round trips while the
//     connection is continuously window-limited. It smooths bandwidth and RTT,
//     expands the receive target monotonically, and emits the corresponding
//     SETTINGS and WINDOW_UPDATE frames through AdjustReceiveWindows.
//
//   - Scheduler applies MAX_CONCURRENT_STREAMS admission, sends control frames
//     before DATA, and uses smooth weighted round robin for DATA. Streams with
//     non-positive send windows are suspended and do not consume WRR turns.
//
// Frame values are transport-neutral. They contain all HTTP/2 fields needed by
// the flow-control and scheduling logic and can be handed to an existing frame
// encoder. HPACK and HTTP request semantics are intentionally outside this
// package.
//
// See RFC 9113 Sections 5.1, 6.5, 6.9, and 7.
package h2flow
