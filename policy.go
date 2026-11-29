package cilium

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// Protocol is an IP protocol number. ProtocolAny is the wildcard used by L4
// rules and compiled map entries.
type Protocol uint8

const (
	ProtocolAny    Protocol = 0
	ProtocolICMP   Protocol = 1
	ProtocolTCP    Protocol = 6
	ProtocolUDP    Protocol = 17
	ProtocolICMPv6 Protocol = 58
	ProtocolSCTP   Protocol = 132
)

var protocolNames = map[Protocol]string{
	ProtocolAny:    "ANY",
	ProtocolICMP:   "ICMP",
	ProtocolTCP:    "TCP",
	ProtocolUDP:    "UDP",
	ProtocolICMPv6: "ICMPv6",
	ProtocolSCTP:   "SCTP",
}

// String returns the conventional protocol name.
func (protocol Protocol) String() string {
	if name, ok := protocolNames[protocol]; ok {
		return name
	}
	return strconv.Itoa(int(protocol))
}

// ParseProtocol accepts protocol names and decimal protocol numbers.
func ParseProtocol(value string) (Protocol, error) {
	switch strings.ToLower(strings.TrimSpace(value)) {
	case "", "any", "*":
		return ProtocolAny, nil
	case "icmp":
		return ProtocolICMP, nil
	case "tcp":
		return ProtocolTCP, nil
	case "udp":
		return ProtocolUDP, nil
	case "icmpv6", "icmp6":
		return ProtocolICMPv6, nil
	case "sctp":
		return ProtocolSCTP, nil
	}
	number, err := strconv.ParseUint(strings.TrimSpace(value), 10, 8)
	if err != nil {
		return ProtocolAny, fmt.Errorf("cilium: invalid protocol %q", value)
	}
	return Protocol(number), nil
}

// Verdict is the compiled decision for a flow.
type Verdict uint8

const (
	VerdictAllow Verdict = 0
	VerdictDeny  Verdict = 1
)

func (verdict Verdict) String() string {
	if verdict == VerdictDeny {
		return "deny"
	}
	return "allow"
}

// Allowed reports whether the verdict permits the flow.
func (verdict Verdict) Allowed() bool {
	return verdict != VerdictDeny
}

// Action is the action attached to a policy rule.
type Action uint8

const (
	ActionAllow Action = 0
	ActionDeny  Action = 1
)

func (action Action) String() string {
	if action == ActionDeny {
		return "Deny"
	}
	return "Allow"
}

func (action Action) verdict() Verdict {
	if action == ActionDeny {
		return VerdictDeny
	}
	return VerdictAllow
}

// PortRange is an inclusive L4 port interval. A zero range (0-0) is the
// Cilium-style wildcard for every port.
type PortRange struct {
	Start uint16
	End   uint16
}

// AllPorts is the wildcard port range.
var AllPorts = PortRange{Start: 0, End: 65535}

// SinglePort returns a one-port range.
func SinglePort(port uint16) PortRange {
	return PortRange{Start: port, End: port}
}

// NewPortRange validates and constructs a port range. If either endpoint is
// zero and the other is zero, the wildcard range is returned.
func NewPortRange(start, end uint16) (PortRange, error) {
	if start == 0 && end == 0 {
		return AllPorts, nil
	}
	if end < start {
		return PortRange{}, fmt.Errorf("cilium: invalid port range %d-%d", start, end)
	}
	return PortRange{Start: start, End: end}, nil
}

// Contains reports whether port is inside the range.
func (portRange PortRange) Contains(port uint16) bool {
	if portRange.Start == 0 && portRange.End == 0 {
		return true
	}
	return port >= portRange.Start && port <= portRange.End
}

func (portRange PortRange) String() string {
	if (portRange.Start == 0 && portRange.End == 0) || (portRange.Start == 0 && portRange.End == 65535) {
		return "0"
	}
	if portRange.Start == portRange.End {
		return strconv.Itoa(int(portRange.Start))
	}
	return fmt.Sprintf("%d-%d", portRange.Start, portRange.End)
}

// ParsePortRange parses "80", "8000-9000", or "0" (all ports).
func ParsePortRange(value string) (PortRange, error) {
	value = strings.TrimSpace(value)
	if value == "" {
		return PortRange{}, errors.New("cilium: empty port range")
	}
	if value == "0" {
		return AllPorts, nil
	}
	parts := strings.Split(value, "-")
	if len(parts) > 2 {
		return PortRange{}, fmt.Errorf("cilium: invalid port range %q", value)
	}
	start64, err := strconv.ParseUint(strings.TrimSpace(parts[0]), 10, 16)
	if err != nil {
		return PortRange{}, fmt.Errorf("cilium: invalid port range %q", value)
	}
	end64 := start64
	if len(parts) == 2 {
		end64, err = strconv.ParseUint(strings.TrimSpace(parts[1]), 10, 16)
		if err != nil {
			return PortRange{}, fmt.Errorf("cilium: invalid port range %q", value)
		}
	}
	if end64 < start64 {
		return PortRange{}, fmt.Errorf("cilium: invalid port range %q", value)
	}
	return PortRange{Start: uint16(start64), End: uint16(end64)}, nil
}

// PortRule describes an L4 protocol and one or more port ranges. An empty
// Ports slice means every port.
type PortRule struct {
	Protocol Protocol
	Ports    []PortRange
}

// NewPortRule constructs a port rule.
func NewPortRule(protocol Protocol, ports ...PortRange) PortRule {
	return PortRule{Protocol: protocol, Ports: append([]PortRange(nil), ports...)}
}

// Peer is an L3 peer. Selector selects endpoint identities, CIDRs select
// network prefixes (after except subtraction), and an empty peer is the
// wildcard "all peers".
type Peer struct {
	Selector *LabelSelector
	CIDRs    []CIDRSelector
}

// AnyPeer returns the L3 wildcard peer.
func AnyPeer() Peer {
	return Peer{}
}

// EndpointPeer builds an endpoint-label peer.
func EndpointPeer(selector LabelSelector) Peer {
	copySelector := selector.clone()
	return Peer{Selector: &copySelector}
}

// CIDRPeer builds a CIDR peer with optional exclusions.
func CIDRPeer(cidr string, except ...string) Peer {
	return Peer{CIDRs: []CIDRSelector{{CIDR: cidr, Except: append([]string(nil), except...)}}}
}

// IngressRule is one ingress allow or deny rule.
type IngressRule struct {
	From    []Peer
	ToPorts []PortRule
	Action  Action
}

// EgressRule is one egress allow or deny rule.
type EgressRule struct {
	To      []Peer
	ToPorts []PortRule
	Action  Action
}

// CiliumNetworkPolicy selects endpoints and declares ingress and/or egress
// rules. A nil direction is not declared. A non-nil direction, including an
// empty slice, activates default deny for that direction only.
type CiliumNetworkPolicy struct {
	Name             string
	EndpointSelector LabelSelector
	Ingress          []IngressRule
	Egress           []EgressRule
}

// Validate checks the policy structure and all nested selectors, CIDRs, and
// port ranges.
func (policy *CiliumNetworkPolicy) Validate() error {
	if policy == nil {
		return errors.New("cilium: nil policy")
	}
	if strings.TrimSpace(policy.Name) == "" {
		return errors.New("cilium: policy name is required")
	}
	if err := policy.EndpointSelector.Validate(); err != nil {
		return fmt.Errorf("policy %q: %w", policy.Name, err)
	}
	for index, rule := range policy.Ingress {
		if err := validateAction(rule.Action); err != nil {
			return fmt.Errorf("policy %q ingress[%d]: %w", policy.Name, index, err)
		}
		for peerIndex, peer := range rule.From {
			if err := validatePeer(peer); err != nil {
				return fmt.Errorf("policy %q ingress[%d].from[%d]: %w", policy.Name, index, peerIndex, err)
			}
		}
		if err := validatePortRules(rule.ToPorts); err != nil {
			return fmt.Errorf("policy %q ingress[%d]: %w", policy.Name, index, err)
		}
	}
	for index, rule := range policy.Egress {
		if err := validateAction(rule.Action); err != nil {
			return fmt.Errorf("policy %q egress[%d]: %w", policy.Name, index, err)
		}
		for peerIndex, peer := range rule.To {
			if err := validatePeer(peer); err != nil {
				return fmt.Errorf("policy %q egress[%d].to[%d]: %w", policy.Name, index, peerIndex, err)
			}
		}
		if err := validatePortRules(rule.ToPorts); err != nil {
			return fmt.Errorf("policy %q egress[%d]: %w", policy.Name, index, err)
		}
	}
	return nil
}

// Clone returns a deep copy of the policy.
func (policy *CiliumNetworkPolicy) Clone() *CiliumNetworkPolicy {
	if policy == nil {
		return nil
	}
	out := &CiliumNetworkPolicy{
		Name:             policy.Name,
		EndpointSelector: policy.EndpointSelector.clone(),
	}
	if policy.Ingress != nil {
		out.Ingress = make([]IngressRule, len(policy.Ingress))
		for i, rule := range policy.Ingress {
			out.Ingress[i] = IngressRule{
				From:    clonePeers(rule.From),
				ToPorts: clonePortRules(rule.ToPorts),
				Action:  rule.Action,
			}
		}
	}
	if policy.Egress != nil {
		out.Egress = make([]EgressRule, len(policy.Egress))
		for i, rule := range policy.Egress {
			out.Egress[i] = EgressRule{
				To:      clonePeers(rule.To),
				ToPorts: clonePortRules(rule.ToPorts),
				Action:  rule.Action,
			}
		}
	}
	return out
}

func (selector LabelSelector) clone() LabelSelector {
	return LabelSelector{
		MatchLabels:      LabelsFromMap(selector.MatchLabels),
		MatchExpressions: cloneRequirements(selector.MatchExpressions),
	}
}

func cloneRequirements(requirements []LabelRequirement) []LabelRequirement {
	if requirements == nil {
		return nil
	}
	out := make([]LabelRequirement, len(requirements))
	for i, requirement := range requirements {
		out[i] = LabelRequirement{
			Key:      requirement.Key,
			Operator: requirement.Operator,
			Values:   append([]string(nil), requirement.Values...),
		}
	}
	return out
}

func clonePeers(peers []Peer) []Peer {
	if peers == nil {
		return nil
	}
	out := make([]Peer, len(peers))
	for i, peer := range peers {
		out[i] = Peer{CIDRs: make([]CIDRSelector, len(peer.CIDRs))}
		if peer.Selector != nil {
			selector := peer.Selector.clone()
			out[i].Selector = &selector
		}
		for j, cidr := range peer.CIDRs {
			out[i].CIDRs[j] = CIDRSelector{
				CIDR:   cidr.CIDR,
				Except: append([]string(nil), cidr.Except...),
			}
		}
	}
	return out
}

func clonePortRules(rules []PortRule) []PortRule {
	if rules == nil {
		return nil
	}
	out := make([]PortRule, len(rules))
	for i, rule := range rules {
		out[i] = PortRule{
			Protocol: rule.Protocol,
			Ports:    append([]PortRange(nil), rule.Ports...),
		}
	}
	return out
}

func validateAction(action Action) error {
	if action != ActionAllow && action != ActionDeny {
		return fmt.Errorf("cilium: invalid action %d", action)
	}
	return nil
}

func validatePeer(peer Peer) error {
	if peer.Selector != nil {
		if err := peer.Selector.Validate(); err != nil {
			return err
		}
	}
	for _, cidr := range peer.CIDRs {
		if err := cidr.Validate(); err != nil {
			return err
		}
	}
	return nil
}

func validatePortRules(rules []PortRule) error {
	for _, rule := range rules {
		for _, portRange := range rule.Ports {
			if portRange.End == 0 && portRange.Start == 0 {
				continue
			}
			if portRange.End < portRange.Start {
				return fmt.Errorf("cilium: invalid port range %d-%d", portRange.Start, portRange.End)
			}
		}
	}
	return nil
}
