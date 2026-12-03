package epaxos

import "strconv"

// Ballot is a unique Paxos ballot number. Term is the epoch/round and Leader
// disambiguates ballots created by different replicas in the same term.
type Ballot struct {
	Term   uint64
	Leader NodeID
}

// IsZero reports whether the ballot is the default PreAccept epoch.
func (b Ballot) IsZero() bool {
	return b.Term == 0 && b.Leader == ""
}

// String renders the ballot as "term:leader".
func (b Ballot) String() string {
	return strconv.FormatUint(b.Term, 10) + ":" + string(b.Leader)
}

// CompareBallot orders ballots by Term first and then Leader. A later
// ballot preempts all earlier ballots for the same instance.
func CompareBallot(a, b Ballot) int {
	if a.Term != b.Term {
		if a.Term < b.Term {
			return -1
		}
		return 1
	}
	if a.Leader < b.Leader {
		return -1
	}
	if a.Leader > b.Leader {
		return 1
	}
	return 0
}

// NextBallot returns the next term for leader.
func NextBallot(current Ballot, leader NodeID) Ballot {
	return Ballot{Term: current.Term + 1, Leader: leader}
}
