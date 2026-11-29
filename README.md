# Kerberos gateway validation

Zero-dependency Go package (`formal.local/w30-1fab1aecc5`) for strict Kerberos v5
and MS-PAC verification. Only the Go standard library is used.

## API

- `ParseASREP`, `ParseTGSREP`, `ParseKDCReply`, `ParseTicket`, `ParseAPReq`
  enforce canonical DER, APPLICATION/msg-type pairing, strict context-tag
  ordering, known etypes, and trailing-byte rejection.
- `ParseEncTicketPart` plus `EncTicketPart.Validate(TicketPolicy)` enforce the
  ticket window, 300-second default skew, lifetime cap, renewable/postdated/
  invalid rules, and `renew-till >= endtime`.
- `ParseEncKDCRepPart` plus `ValidateKDCResponse` bind encrypted reply parts to
  the request nonce, service principal, and outer reply.
- `EncTicketPart.PAC` / `ExtractPAC` unwrap `AD-IF-RELEVANT` and
  `AD-WIN2K-PAC`; `ParsePAC` validates the little-endian PACTYPE directory.
- `VerifyPAC` binds `ClientId` to `authtime` and `CLIENT_INFO.Name` to the
  principal, then verifies `SERVER_CHECKSUM` and `PRIVSVR_CHECKSUM` in constant
  time over the canonical PAC with both signature values zeroed. Both keys are
  mandatory.

The PAC APIs accept pre-derived checksum keys (`Kc`) directly. During
verification, an AES long-term key is also accepted: the package derives `Kc`
for key usage 17 using RFC 3961/3962 (and RFC 8009 for AES128/SHA-256), then
tries both forms. `DeriveKerberosChecksumKey` exposes that derivation for
callers that want to cache `Kc`.

```go
reply, err := kerberos.ParseTGSREP(token)
if err != nil { /* reject */ }

ticket, err := kerberos.ParseEncTicketPart(decryptedTicket)
if err != nil { /* reject */ }
if err := ticket.Validate(kerberos.TicketPolicy{Now: time.Now()}); err != nil {
	/* reject expired, not-yet-valid, or over-long ticket */
}

pac, err := ticket.PAC()
if err != nil { /* reject */ }
_, err = kerberos.VerifyPAC(pac, ticket.AuthTime, ticket.CName,
	kerberos.PACVerifyOptions{ServiceKey: serviceKc, KDCKey: kdcKc})
```

Run the concurrency-enabled suite with:

```sh
go test -race ./...
```
