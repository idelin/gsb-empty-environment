package epaxos

// CheckFastPath checks an exact Fast-Path quorum set. Every vote must be
// valid and every returned attribute tuple must be exactly equal.
//
// The caller is responsible for selecting q nodes containing the leader when
// modeling a one-RTT quorum. Use EvaluateFastPath when all collected replies
// are available and an agreeing q-set should be discovered.
func CheckFastPath(quorum int, votes []FastVote) FastPathResult {
	result := FastPathResult{Quorum: quorum, Responses: len(votes)}
	if quorum <= 0 {
		result.Reason = "invalid fast quorum"
		return result
	}
	if len(votes) < quorum {
		result.Reason = "not enough PreAccept responses"
		return result
	}

	for _, vote := range votes {
		if !vote.OK {
			result.Reason = "a PreAccept vote was rejected"
			return result
		}
	}

	agreed := NormalizeAttributes(votes[0].Attrs)
	agreeing := make([]NodeID, 0, len(votes))
	for _, vote := range votes {
		if !vote.Attrs.Equal(agreed) {
			result.Reason = "PreAccept dependency attributes disagree"
			return result
		}
		agreeing = append(agreeing, vote.Node)
	}

	result.Fast = true
	result.Attributes = agreed
	result.Agreeing = agreeing
	return result
}

// EvaluateFastPath discovers whether any group of FastQuorumSize(n) replies
// returned identical attributes. Vote order is preserved for deterministic
// selection of the first matching quorum.
func EvaluateFastPath(n int, votes []FastVote) FastPathResult {
	quorum, err := FastQuorumSize(n)
	if err != nil {
		return FastPathResult{Quorum: 0, Responses: len(votes), Reason: err.Error()}
	}

	valid := make([]FastVote, 0, len(votes))
	for _, vote := range votes {
		if vote.OK {
			valid = append(valid, vote)
		}
	}

	for i := range valid {
		group := []FastVote{valid[i]}
		for j := i + 1; j < len(valid); j++ {
			if valid[j].Attrs.Equal(valid[i].Attrs) {
				group = append(group, valid[j])
			}
		}
		if len(group) >= quorum {
			return CheckFastPath(quorum, group[:quorum])
		}
	}

	return CheckFastPath(quorum, valid)
}

// FastVotesFromPreAccept converts protocol responses to FastVote values.
func FastVotesFromPreAccept(responses []PreAcceptResponse) []FastVote {
	votes := make([]FastVote, 0, len(responses))
	for _, response := range responses {
		votes = append(votes, FastVote{
			Node:   response.From,
			OK:     response.OK,
			Attrs:  response.Attrs,
			Reason: response.Reason,
		})
	}
	return votes
}
