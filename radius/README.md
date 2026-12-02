# RADIUS codec and replay cache

Package `radius` implements the RFC 2865/2866/2869 wire features required by
an AAA gateway using only the Go standard library.

Import path:

```go
import "prescreen.local/ps-1e76989061/radius"
```

## Parsing and encoding

```go
packet, err := radius.DecodePacket(datagram)
if err != nil {
    return err
}

for _, attr := range packet.Attributes {
    // attr.Type and attr.Value are bounded TLV fields.
}

wire, err := packet.Encode()
```

`DecodePacket` validates the 20-byte header, declared Length, every TLV
boundary and attribute lengths. Bytes after the declared RADIUS Length are
ignored as RFC 2865 padding.

## User-Password

```go
ciphertext, err := radius.EncryptUserPassword(
    password,
    packet.Authenticator[:],
    sharedSecret,
)
packet.SetAttribute(radius.Attribute{
    Type:  radius.AttrUserPassword,
    Value: ciphertext,
})

password, err := packet.UserPassword(sharedSecret)
```

The implementation uses the RFC 2865 16-byte block chain:
`MD5(secret + RequestAuthenticator)` for block one and
`MD5(secret + previousCiphertext)` for later blocks.

## VSA and long attributes

```go
vsa, err := radius.EncodeVSA(9, 1, []byte("shell:user=alice"))
items, err := radius.DecodeVSAs(vsa)

// RFC 6929 Long Extended Type fragments with the M flag.
fragments, err := radius.EncodeLongExtended(7, largeValue)
packet.Attributes = append(packet.Attributes, fragments...)
logical, err := radius.DecodeLongExtended(packet.Attributes)

// RFC 8044-style consecutive same-type concat chunks.
chunks := radius.EncodeConcatAttribute(radius.AttrReplyMessage, largeValue)
value, err := radius.JoinConcatChain(chunks, radius.AttrReplyMessage)
```

## Authenticators

Access-Request Message-Authenticator uses HMAC-MD5 over the complete packet
with Type 80 zeroed:

```go
signed, err := radius.SignAccessRequest(request, secret)
err = radius.VerifyMessageAuthenticator(signed, secret)
```

Responses use the RFC 2869/RFC 3579 response form: the matching Request
Authenticator occupies the header position in the HMAC input and Type 80 is
zeroed. Type 80 is signed before the Response Authenticator:

```go
responseWire, err := radius.SignResponse(response, request, secret)
err = radius.VerifyResponse(responseWire, request, secret)
```

Accounting-Request checksums zero the 16-byte Authenticator position before
MD5 and append the shared secret:

```go
err = radius.VerifyAccountingRequestAuthenticator(accountingRequest, secret)
```

## Replay deduplication

```go
cache := radius.NewReplayCache(60 * time.Second)

if cached, ok := cache.Check(clientIP, packet.Identifier); ok {
    return cached, nil // idempotent replay response
}

response := handle(packet)
cache.Store(clientIP, packet.Identifier, response)
```

The key is exactly `(ClientIP, Identifier)`. `Lookup`/`Remember` additionally
bind an entry to the exact request bytes so a reused identifier with
different content does not reuse an unrelated response.

The higher-level `radius.Gateway` wires verification, cache lookup, handler
execution and response signing together:

```go
gateway := radius.NewGateway(handler, secret)
response, replay, err := gateway.HandlePacket(clientIP, datagram)
```

A minimal UDP listener is also available:

```go
err := radius.ServeUDP(ctx, ":1812", gateway)
```

## Tests

```sh
go test ./radius/... -count=1
go test -race ./radius -count=1
go vet ./...
```

The test suite includes the RFC 2865 `nemo`/`arctangent`/`xyzzy5461` layout
and independent reference bytes for Type 80 and Response Authenticator,
multi-block passwords, nested VSA chains, long-attribute reassembly,
tampered authenticators, malformed out-of-bounds lengths, randomized mutation
input, TTL expiry and concurrent cache use.
