// Package accesscheck implements a strict, standard-library-only model of the
// Windows access-check decision used by cross-platform policy compliance tools.
//
// The package models canonical S-1 SIDs, token group attributes, mandatory
// integrity labels, ordered allow/deny DACLs, and the AppContainer/LPAC dual
// principal gate. Call AccessCheck with an AccessToken and SecurityDescriptor;
// the returned Decision contains the ACCESS_ALLOWED or ACCESS_DENIED verdict,
// the stage that rejected the request, and per-gate mask accounting.
//
// A nil SecurityDescriptor.DACL represents a NULL DACL and grants access. A
// non-nil DACL with an empty ACE slice represents an empty DACL and denies all
// discretionary access except the owner's narrow READ_CONTROL/WRITE_DAC rights.
package accesscheck
