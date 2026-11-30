package certmigration

type pathfinder struct {
	ev        *evaluator
	state     ReleaseState
	client    FeatureMask
	allowed   map[Algorithm]bool
	anchors   []activeAnchor
	anchorIDs map[CertificateID]bool
	banned    map[CertificateID]bool
	nodes     []TruncationNode
}

type findResult struct {
	path   []PathEdge
	failed bool
}

func findCompliantPath(ev *evaluator, target Target, state ReleaseState, client FeatureMask, active []activeAnchor, available []Algorithm) ([]PathEdge, *TruncationSet) {
	allowed := make(map[Algorithm]bool, len(available))
	for _, algorithm := range available {
		allowed[algorithm] = true
	}

	finder := &pathfinder{
		ev:        ev,
		state:     state,
		client:    client,
		allowed:   allowed,
		anchors:   active,
		anchorIDs: make(map[CertificateID]bool, len(active)),
		banned:    make(map[CertificateID]bool),
		nodes: []TruncationNode{{
			Index:       0,
			Parent:      0,
			Certificate: target.Leaf,
		}},
	}
	for _, anchor := range active {
		finder.anchorIDs[anchor.cert.ID] = true
		if anchor.banned {
			finder.banned[anchor.cert.ID] = true
		}
	}

	seen := map[CertificateID]bool{target.Leaf: true}
	result := finder.dfs(0, target.Leaf, target.Purpose, seen, nil)
	if result.path != nil {
		return result.path, nil
	}

	truncated := &TruncationSet{
		Leaf:                target.Leaf,
		Purpose:             target.Purpose,
		Client:              client,
		AvailableAlgorithms: append([]Algorithm(nil), available...),
		ActiveAnchors:       activeCertificateIDs(active),
		BannedKeyIDs:        append([]KeyID(nil), ev.spec.BannedKeys...),
		Nodes:               finder.nodes,
	}
	return nil, truncated
}

func (finder *pathfinder) dfs(nodeIndex uint32, certID CertificateID, purpose Purpose, seen map[CertificateID]bool, path []PathEdge) findResult {
	cert := finder.ev.certByID[certID]
	if !certAllowsPurpose(cert, purpose) {
		finder.nodes[nodeIndex].TerminalReason = RejectPurpose
		return findResult{failed: true}
	}

	if len(path) > 0 && finder.anchorIDs[certID] {
		if finder.banned[certID] {
			finder.nodes[nodeIndex].TerminalReason = RejectBannedAnchor
			return findResult{failed: true}
		}
		finder.nodes[nodeIndex].TerminalReason = ""
		return findResult{path: append([]PathEdge(nil), path...)}
	}

	edges := finder.ev.edgesBySubject[certID]
	if len(edges) == 0 {
		finder.nodes[nodeIndex].TerminalReason = RejectNoIssuerEdge
		return findResult{failed: true}
	}

	for _, edge := range edges {
		reason := finder.rejectEdge(edge, purpose, seen)
		if reason != "" {
			finder.nodes[nodeIndex].RejectedEdges = append(finder.nodes[nodeIndex].RejectedEdges, RejectedEdge{
				Edge:   PathEdge{Subject: edge.Subject, Issuer: edge.Issuer, Algorithm: edge.Algorithm},
				Reason: reason,
			})
			continue
		}

		child := TruncationNode{
			Index:       uint32(len(finder.nodes)),
			Parent:      nodeIndex,
			Certificate: edge.Issuer,
		}
		finder.nodes = append(finder.nodes, child)
		childIndex := child.Index
		finder.nodes[nodeIndex].Children = append(finder.nodes[nodeIndex].Children, childIndex)

		nextPath := append(append([]PathEdge(nil), path...), PathEdge{
			Subject:   edge.Subject,
			Issuer:    edge.Issuer,
			Algorithm: edge.Algorithm,
		})
		seen[edge.Issuer] = true
		result := finder.dfs(childIndex, edge.Issuer, purpose, seen, nextPath)
		delete(seen, edge.Issuer)
		if result.path != nil {
			return result
		}
	}

	if finder.nodes[nodeIndex].TerminalReason == "" && len(finder.nodes[nodeIndex].Children) == 0 {
		finder.nodes[nodeIndex].TerminalReason = RejectNoActiveAnchor
	}
	return findResult{failed: true}
}

func (finder *pathfinder) rejectEdge(edge Edge, purpose Purpose, seen map[CertificateID]bool) RejectReason {
	if seen[edge.Issuer] {
		return RejectCertificateReused
	}
	if !finder.allowed[edge.Algorithm] {
		return RejectAlgorithmRetired
	}
	if !featuresCompatible(edge.RequiredFeatures, edge.ForbiddenFeatures, finder.client) {
		return RejectClientFeature
	}

	issuer := finder.ev.certByID[edge.Issuer]
	if !finder.anchorIDs[edge.Issuer] && !certAllowsPurpose(issuer, purpose) {
		return RejectPurpose
	}

	active, isActive := finder.activeAnchor(edge.Issuer)
	if isActive {
		if !featuresCompatible(active.groupEdge.RequiredFeatures, active.groupEdge.ForbiddenFeatures, finder.client) {
			return RejectClientFeature
		}
		if active.banned {
			return RejectBannedAnchor
		}
		return ""
	}
	return ""
}

func (finder *pathfinder) activeAnchor(id CertificateID) (activeAnchor, bool) {
	for _, anchor := range finder.anchors {
		if anchor.cert.ID == id {
			return anchor, true
		}
	}
	return activeAnchor{}, false
}
