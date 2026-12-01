// Package pac implements a strict, pure-Go standard-library verifier for the
// Microsoft Privilege Attribute Certificate (MS-PAC) binary carried inside
// Kerberos service tickets (ST) and cross-forest referral tickets (TGT).
//
// The package is intended to be imported by an enterprise domain-controller
// audit service or Kerberos proxy that must validate a PAC before releasing a
// ticket. It has no third-party dependencies and never touches the network.
//
// Threat model covered:
//
//   - Silver Ticket: an attacker who holds the target service long-term key can
//     recompute PAC_SERVER_CHECKSUM over a forged PAC, but cannot produce a
//     valid PAC_PRIVSVR_CHECKSUM (KDC/krbtgt signature) over the server
//     signature value. Verify checks both signatures in the MS-PAC chain.
//   - NoPac (CVE-2021-42287 / CVE-2021-42278): the PAC_CLIENT_INFO name and
//     ClientId and the PAC_REQUESTOR_SID / LOGON_INFO principal SID are bound
//     to the ticket cname, authtime and the policy-resolved principal SID, so
//     same-name machine-account impersonation (e.g. "DC01" vs "DC01$") is
//     rejected.
//   - Cross-domain ExtraSids / ResourceGroupIds privilege injection: every
//     extra and resource SID is passed through a cross-domain SID filter that
//     rejects untrusted domain prefixes and high-risk privileged RIDs such as
//     512 (Domain Admins) and 519 (Enterprise Admins).
//
// Wire layout and crypto follow [MS-PAC], [MS-DTYP], [MS-KILE] and RFC 3962
// (HMAC-SHA1-96 with AES-128/256 keys).
package pac
