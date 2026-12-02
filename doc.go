// Package pcepsec implements a standard-library-only security boundary for
// PCEP stateful LSP control in a multi-tenant SDN controller.
//
// DecodeFrame validates the PCEP common header, object headers, object
// lengths, P/I flags, reserved bits, and message boundaries. A Manager
// associates authenticated PCEP sessions with tenant and PCC identities,
// records OPEN capabilities and LSP delegation, rejects unclosed SRP-ID
// reuse, enforces PCUpd/PCInitiate ownership rules, and checks ERO hops
// against XRO and tenant path exclusions.
//
// Protocol failures are returned as *PCEPError values carrying the Error-Type
// and Error-Value needed to build a PCErr response.
package pcepsec
