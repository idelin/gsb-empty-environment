// Package kerberos provides strict, standard-library-only validation for
// Kerberos v5 KDC replies, tickets, and MS-PAC authorization data.
//
// The package deliberately does not perform Kerberos decryption.  Callers
// decrypt Ticket.EncPart / KDCReply.EncPart / APReq.Authenticator with their
// own service or session keys, then pass the plaintext EncTicketPart,
// EncKDCRepPart, and PAC buffers to this package.
//
// Security properties:
//   - ASN.1 decoding accepts only canonical definite-length DER, rejects
//     trailing data, unknown/duplicate context tags, and non-minimal integers.
//   - Ticket validation enforces pvno, msg-type, principal/string hygiene,
//     clock skew, lifetime, renewal, postdated/invalid flags, and nonce binding.
//   - PAC validation checks the little-endian directory, non-overlapping
//     8-byte-aligned buffers, CLIENT_INFO binding, and both server and KDC
//     HMAC signatures over the canonical PAC with both signature values zeroed.
//
// Example:
//
//	reply, err := kerberos.ParseTGSREP(gssToken)
//	if err != nil { ... }
//	plain := decrypt(reply.EncPart)          // caller-owned crypto
//	ticket, err := kerberos.ParseEncTicketPart(ticketPlaintext)
//	if err != nil { ... }
//	if err := ticket.Validate(kerberos.TicketPolicy{Now: now}); err != nil { ... }
//	pacBytes, err := ticket.PAC()
//	if err != nil { ... }
//	_, err = kerberos.VerifyPAC(pacBytes, ticket.AuthTime, ticket.CName,
//	    kerberos.PACVerifyOptions{
//	        ServiceKey: serviceAESKey,        // long-term key or Kc
//	        KDCKey:     kdcAESKey,            // long-term key or Kc
//	    })
package kerberos
