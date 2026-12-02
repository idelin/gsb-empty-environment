// Package alertgw implements an Alertmanager-style recursive routing tree
// together with a per-(receiver, group_key) notification aggregation state
// machine.
//
// # Routing
//
// A Route node carries label matchers supporting =, !=, =~ and !~.
// Matchers are evaluated depth-first in declaration order. A route with
// Continue == false stops sibling traversal at the first branch that
// matches; a route with Continue == true lets matching continue with the
// following sibling branches, so one alert can be delivered to several
// receivers. Child routes inherit the nearest non-zero group_by and timing
// configuration of their ancestors; the package defaults are
// group_by=[alertname], group_wait=30s, group_interval=5m and
// repeat_interval=1h.
//
// # Group state machine
//
// For every (receiver, group_key) pair the Dispatcher keeps a Group that
// stores the latest state of each fingerprinted alert. A pluggable Clock
// (the package ships a deterministic VirtualClock) drives three windows:
//
//   - group_wait: the first notification of a fresh group is released at
//     first_alert_time + group_wait, batching every alert and transition
//     observed in the window.
//   - group_interval: after the first flush, a real content change
//     (new alert, resolved alert, update) arms an aggregation window of
//     group_interval; changes arriving while the window is open are
//     merged into the same incremental notification.
//   - repeat_interval: with no pending change, the current snapshot is
//     re-sent at last_send_time + repeat_interval.
//
// A notification whose snapshot contains only resolved alerts is the
// final recovery notice: after it is delivered the group drains and no
// repeat storm is produced; a later re-fire reopens the group with a fresh
// group_wait cycle.
//
// Mute Time Intervals (and an optional programmatic mute checker) defer
// non-urgent notifications until the mute window ends while preserving
// all group state. Notifications carrying an urgent alert (by default a
// severity of critical/emergency/fatal/page/p0) bypass muting.
//
// The package uses only the Go standard library.
package alertgw
