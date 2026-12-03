// Package jmap provides a standard-library-only JMAP batch executor and
// monotonic state-cursor synchronization engine.
//
// The package implements ordered method-call execution, RFC 8620
// ResultReference resolution with JSON Pointer and "*" array mapping,
// bounded per-account change history, Email/changes style cursors, and
// QueryChanges membership/order patches.
package jmap
