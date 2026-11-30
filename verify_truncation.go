package certmigration

import (
	"errors"
	"fmt"
)

func verifyTruncationSet(ev *evaluator, proof *FailureProof) error {
	set := proof.TruncatedSet
	if set.Leaf != proof.Target.Leaf || set.Purpose != proof.Target.Purpose || set.Client != proof.Client {
		return errors.New("truncation set target context does not match the failure proof")
	}
	if !equalAlgorithms(set.AvailableAlgorithms, proof.AvailableAlgorithms) {
		return errors.New("truncation set algorithms do not match the failure proof")
	}
	banned := make(map[KeyID]bool, len(set.BannedKeyIDs))
	for _, key := range set.BannedKeyIDs {
		banned[key] = true
	}
	for _, key := range ev.spec.BannedKeys {
		if !banned[key] {
			return errors.New("truncation set omits a banned key")
		}
	}
	if len(set.Nodes) == 0 || set.Nodes[0].Index != 0 || set.Nodes[0].Parent != 0 || set.Nodes[0].Certificate != set.Leaf {
		return errors.New("truncation set root is invalid")
	}

	nodes := make(map[uint32]*TruncationNode, len(set.Nodes))
	for i := range set.Nodes {
		node := &set.Nodes[i]
		if node.Index != uint32(i) {
			return errors.New("truncation node indexes are not compressed")
		}
		if _, exists := nodes[node.Index]; exists {
			return errors.New("truncation node index is duplicated")
		}
		nodes[node.Index] = node
	}

	allowed := make(map[Algorithm]bool, len(set.AvailableAlgorithms))
	for _, algorithm := range set.AvailableAlgorithms {
		allowed[algorithm] = true
	}
	activeAnchors := ev.activeAnchors(proof.State, proof.Client)
	if !equalCertificateIDs(set.ActiveAnchors, activeCertificateIDs(activeAnchors)) {
		return errors.New("truncation set active anchors do not match the release state")
	}
	anchorMap := make(map[CertificateID]activeAnchor, len(activeAnchors))
	for _, anchor := range activeAnchors {
		anchorMap[anchor.cert.ID] = anchor
	}

	reachableNodes := map[uint32]bool{0: true}
	queue := []uint32{0}
	for len(queue) > 0 {
		current := queue[0]
		queue = queue[1:]
		for _, child := range nodes[current].Children {
			if !reachableNodes[child] {
				reachableNodes[child] = true
				queue = append(queue, child)
			}
		}
	}
	if len(reachableNodes) != len(nodes) {
		return errors.New("truncation set contains an unreachable node")
	}

	for index, node := range set.Nodes {
		if index > 0 {
			parent, exists := nodes[node.Parent]
			if !exists || node.Parent >= node.Index {
				return errors.New("truncation node parent is invalid")
			}
			childListed := false
			for _, child := range parent.Children {
				if child == node.Index {
					childListed = true
				}
			}
			if !childListed {
				return errors.New("truncation node is not listed by its parent")
			}
			if !edgeConnects(ev, parent.Certificate, node.Certificate) {
				return errors.New("truncation child is not connected by a graph edge")
			}
		}

		cert, exists := ev.certByID[node.Certificate]
		if !exists {
			return errors.New("truncation node references an unknown certificate")
		}

		seen, err := truncationPath(set, node.Index)
		if err != nil {
			return err
		}

		anchor, isAnchor := anchorMap[node.Certificate]
		if isAnchor && node.Index != 0 {
			if len(node.Children) != 0 || len(node.RejectedEdges) != 0 {
				return errors.New("anchor truncation node must be a leaf")
			}
			if anchor.banned {
				if node.TerminalReason != RejectBannedAnchor {
					return errors.New("banned anchor terminal reason is invalid")
				}
			} else if node.TerminalReason != "" {
				return errors.New("allowed anchor must terminate without rejection")
			}
			continue
		}

		if node.TerminalReason == RejectBannedAnchor {
			return errors.New("non-anchor truncation terminal reason is invalid")
		}

		purposeRejected := !certAllowsPurpose(cert, set.Purpose)
		edges := ev.edgesBySubject[node.Certificate]
		expectedRejected := 0
		for _, edge := range edges {
			reason := verifyEdgeRejection(ev, proof.State, set, edge, seen, allowed, anchorMap)
			if reason == "" {
				continue
			}
			expectedRejected++
			if !hasRejectedEdge(node.RejectedEdges, edge, reason) {
				return fmt.Errorf("truncation node %d is missing rejected edge to %q", node.Index, edge.Issuer)
			}
		}

		if purposeRejected {
			if node.TerminalReason != RejectPurpose || len(node.Children) != 0 || len(node.RejectedEdges) != 0 {
				return errors.New("purpose-rejected truncation node is invalid")
			}
			continue
		}
		if len(edges) == 0 {
			if node.TerminalReason != RejectNoIssuerEdge || len(node.Children) != 0 || expectedRejected != 0 {
				return errors.New("no-edge truncation node is invalid")
			}
			continue
		}
		if expectedRejected != len(node.RejectedEdges) {
			return errors.New("truncation node contains an unexpected rejected edge")
		}
		if len(node.Children) == 0 {
			if node.TerminalReason != RejectNoActiveAnchor && node.TerminalReason != RejectNoIssuerEdge {
				return errors.New("dead-end truncation terminal reason is invalid")
			}
			if expectedRejected != len(edges) {
				return errors.New("dead-end truncation node did not reject every candidate edge")
			}
		} else if node.TerminalReason != "" {
			return errors.New("branching truncation node must not carry a terminal reason")
		}
	}
	return nil
}

func edgeConnects(ev *evaluator, subject, issuer CertificateID) bool {
	for _, edge := range ev.edgesBySubject[subject] {
		if edge.Issuer == issuer {
			return true
		}
	}
	return false
}

func truncationPath(set *TruncationSet, nodeIndex uint32) (map[CertificateID]bool, error) {
	seen := make(map[CertificateID]bool)
	current := nodeIndex
	for {
		node := set.Nodes[current]
		if seen[node.Certificate] {
			return nil, errors.New("truncation path reuses a certificate")
		}
		seen[node.Certificate] = true
		if current == 0 {
			break
		}
		current = node.Parent
	}
	return seen, nil
}

func verifyEdgeRejection(ev *evaluator, state ReleaseState, set *TruncationSet, edge Edge, seen map[CertificateID]bool, allowed map[Algorithm]bool, anchors map[CertificateID]activeAnchor) RejectReason {
	if seen[edge.Issuer] {
		return RejectCertificateReused
	}
	if !allowed[edge.Algorithm] {
		return RejectAlgorithmRetired
	}
	if !featuresCompatible(edge.RequiredFeatures, edge.ForbiddenFeatures, set.Client) {
		return RejectClientFeature
	}
	if anchor, isAnchor := anchors[edge.Issuer]; isAnchor {
		if anchor.banned {
			return RejectBannedAnchor
		}
		return ""
	}
	issuer := ev.certByID[edge.Issuer]
	if !certAllowsPurpose(issuer, set.Purpose) {
		return RejectPurpose
	}
	for _, anchor := range ev.activeByState[state] {
		if anchor.cert.ID == edge.Issuer {
			return RejectClientFeature
		}
	}
	return ""
}

func hasRejectedEdge(rejected []RejectedEdge, edge Edge, reason RejectReason) bool {
	for _, candidate := range rejected {
		if candidate.Edge.Subject == edge.Subject && candidate.Edge.Issuer == edge.Issuer && candidate.Edge.Algorithm == edge.Algorithm && candidate.Reason == reason {
			return true
		}
	}
	return false
}

func verifyPath(spec *MigrationSpec, target Target, path []PathEdge) error {
	if len(path) == 0 {
		return errors.New("valid path cannot be empty")
	}
	edgeByKey := make(map[string]Edge)
	for _, edge := range spec.Edges {
		edgeByKey[pathEdgeKey(PathEdge{Subject: edge.Subject, Issuer: edge.Issuer, Algorithm: edge.Algorithm})] = edge
	}
	seen := map[CertificateID]bool{target.Leaf: true}
	current := target.Leaf
	for _, step := range path {
		if step.Subject != current {
			return errors.New("path is not connected")
		}
		edge, exists := edgeByKey[pathEdgeKey(step)]
		if !exists {
			return errors.New("path uses an edge not present in the certificate graph")
		}
		if seen[edge.Issuer] {
			return errors.New("path reuses a certificate")
		}
		seen[edge.Issuer] = true
		current = edge.Issuer
	}
	return nil
}

func verifyPathForContext(ev *evaluator, state ReleaseState, client FeatureMask, target Target, path []PathEdge) error {
	spec := ev.spec
	active := ev.activeAnchors(state, client)
	anchors := make(map[CertificateID]activeAnchor, len(active))
	for _, anchor := range active {
		anchors[anchor.cert.ID] = anchor
	}
	allowed := make(map[Algorithm]bool, len(ev.algorithmsState[state]))
	for _, algorithm := range ev.algorithmsState[state] {
		allowed[algorithm] = true
	}

	leaf := ev.certByID[target.Leaf]
	if !certAllowsPurpose(leaf, target.Purpose) {
		return errors.New("path leaf does not satisfy target purpose")
	}
	current := target.Leaf
	for _, step := range path {
		edge, ok := findSpecEdge(spec, step)
		if !ok {
			return errors.New("path edge is absent from specification")
		}
		if edge.Subject != current {
			return errors.New("path is not connected")
		}
		if !allowed[edge.Algorithm] {
			return errors.New("path uses an algorithm retired in this state")
		}
		if !featuresCompatible(edge.RequiredFeatures, edge.ForbiddenFeatures, client) {
			return errors.New("path edge is not available to this client")
		}

		anchor, isAnchor := anchors[edge.Issuer]
		if !isAnchor {
			issuer := ev.certByID[edge.Issuer]
			if !certAllowsPurpose(issuer, target.Purpose) {
				return errors.New("intermediate certificate exceeds purpose constraints")
			}
			if hasAnyAnchor(ev.activeByState[state], edge.Issuer) {
				return errors.New("anchor is unavailable to this client")
			}
		} else if anchor.banned {
			return errors.New("path ends at a banned anchor")
		}
		current = edge.Issuer
	}
	if _, ok := anchors[current]; !ok {
		return errors.New("path does not end at an active client anchor")
	}
	return nil
}

func findSpecEdge(spec *MigrationSpec, wanted PathEdge) (Edge, bool) {
	for _, edge := range spec.Edges {
		if edge.Subject == wanted.Subject && edge.Issuer == wanted.Issuer && edge.Algorithm == wanted.Algorithm {
			return edge, true
		}
	}
	return Edge{}, false
}

func hasAnyAnchor(anchors []activeAnchor, id CertificateID) bool {
	for _, anchor := range anchors {
		if anchor.cert.ID == id {
			return true
		}
	}
	return false
}

func pathEdgeKey(edge PathEdge) string {
	return string(edge.Subject) + "\x00" + string(edge.Issuer) + "\x00" + string(edge.Algorithm)
}

func equalStates(left, right []ReleaseState) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

func equalClients(left, right []FeatureMask) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

func equalAlgorithms(left, right []Algorithm) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

func equalGroups(left, right []GroupID) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

func equalCertificateIDs(left, right []CertificateID) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}
