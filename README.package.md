# flowspec — zero-dependency Go BGP Flow Specification toolkit

`flowspec` implements RFC 8955 (Dissemination of Flow Specification Rules,
IPv4) and RFC 8956 (Flow Specification for IPv6) using only the Go standard
library. It targets the control plane of a provider-edge router that must
decode, validate, order and compile Flow Spec NLRI into a packet classifier.

## Capabilities

- **NLRI codec** — component types 1–12 (destination/source prefix, IP
  protocol, source/destination/any port, ICMP type/code, TCP flags, packet
  length, DSCP, fragment flags) with RFC 8955 §4.2 variable-length framing.
- **Operand expression engine** — AND-bound operands bind tighter than the
  implicit OR; NOT negation and LT/GT ordering plus MATCH bit masks evaluate
  exactly as specified in RFC 8955 §4.2.2.1.
- **Deterministic total order** — `CompareRules`/`SortRules` implement the
  RFC 8955 §5.1 procedure: component types ascending, prefixes compared over
  common-prefix bits with longer (more-specific) prefixes first, and equal
  non-prefix types compared by their encoded byte string.
- **RFC 8955 §6 validation** — a unicast `RIB` binary trie provides longest
  prefix match and strict more-specific traversal. A rule is valid only with a
  type-1 destination prefix whose best covering route and every more-specific
  best route share the rule's origin AS. Cache plus RIB revision numbering
  supports targeted and full incremental revalidation.
- **Extended-community actions** — `traffic-rate` (rate limit and zero-rate
  discard), `traffic-action` (Terminal/Sample), `redirect` (VRF steering) and
  `traffic-marking` (DSCP rewrite), with deterministic conflict resolution.
- **Classifier** — validated rules are compiled in total order; non-terminal
  rules chain and stack their actions, while a discard or Terminal rule ends
  evaluation.

## Layout

| File | Responsibility |
| --- | --- |
| `doc.go` | Package overview, AFI/SAFI and component/flag constants |
| `types.go` | Operator, operand, component and rule model, wire flag bits |
| `wire.go` | NLRI and operand marshal/unmarshal, variable-length integers |
| `order.go` | RFC 8955 §5.1 total-order comparator and stable sort |
| `expr.go` | AND/OR/NOT expression evaluation and packet matching |
| `rib.go` | Concurrent unicast RIB trie with LPM and more-specific lookup |
| `validation.go` | RFC 8955 §6 validation, caching and incremental revalidation |
| `actions.go` | Extended-community codecs and action conflict resolution |
| `classifier.go` | Compilation and ordered, Terminal-aware classification |
| `builders.go` | Ergonomic constructors for prefixes, operands and rules |

## Operator wire encoding

The first operand octet keeps the standard RFC 8955 §4.2.2 layout: high nibble
for EOL/AND/NOT/reserved, low nibble for value length. EQ and NEQ are the
standard values (`0x00` and NOT `0x10`). The reserved `0x20` bit is used to
carry the ordered comparisons required by the packet-length component without
changing any standard framing:

| Operator | High nibble | Notes |
| --- | --- | --- |
| `OpEQ` | `0x00` | RFC default |
| `OpNEQ` | `0x10` | RFC NOT bit |
| `OpLT` | `0x20` | reserved bit |
| `OpGT` | `0x30` | reserved bit + NOT |
| `OpMatch` | `0x00` | double-width `value‖mask` payload on TCP-flag/fragment components |

## Quick start

```go
rib := flowspec.NewRIB()
rib.Add(flowspec.UniRoute{Prefix: flowspec.MustPrefix("10.0.0.0/8"), OriginAS: 65001})

rule := flowspec.NewRule(flowspec.AFIIPv4, 65001,
    flowspec.PrefixComponent(flowspec.TypeDstPrefix, flowspec.MustPrefix("10.0.0.0/8")),
    flowspec.ScalarComponent(flowspec.TypeDstPort, flowspec.Eq(flowspec.Scalar(22, 2))),
).WithID("block-ssh").WithActions(flowspec.TrafficRateEC(0))

engine := flowspec.Compile([]*flowspec.Rule{rule}, flowspec.NewValidator(rib))
decision := engine.Classify(flowspec.Packet{
    DstAddr: flowspec.MustPrefix("10.1.2.3/32").Addr(),
    HasPorts: true, DstPort: 22,
})
// decision.Verdict == flowspec.VerdictDiscard
```

## Validation semantics

`Validator.Validate` distinguishes every rejection case required by RFC 8955
§6 through `InvalidReason`:

- `ReasonNoDstPrefix` — no mandatory type-1 component.
- `ReasonNoRoute` — no unicast route covers the destination prefix.
- `ReasonCoveringAS` — best covering route origin AS differs.
- `ReasonMoreSpecificAS` — a strict sub-prefix best route has a different
  origin AS (the malicious broad-discard injection vector).

After a RIB change, `AffectedBy` identifies rules whose destination prefix
intersects the changed prefix for targeted `Revalidate`, while `RevalidateAll`
returns only the rules whose validity actually transitioned.

## Tests

`go test ./...` covers the acceptance scenarios: complex mixed-component
§5.1 ordering, more-specific AS mismatch interception, AND/OR/NOT bit-mask
evaluation, malformed NLRI rejection, IPv4/IPv6 round trips and Terminal=0
multi-rule action chaining.
