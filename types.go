package certmigration

const (
	MaxUpdates  = 16
	MaxFeatures = 16
)

type (
	Algorithm     string
	CertificateID string
	KeyID         string
	UpdateID      string
	GroupID       string
	Purpose       string
	TargetID      string
	FeatureMask   uint16
	ReleaseState  uint16
)

type Certificate struct {
	ID       CertificateID
	KeyID    KeyID
	Purposes []Purpose
}

type Edge struct {
	Issuer            CertificateID
	Subject           CertificateID
	Algorithm         Algorithm
	RequiredFeatures  FeatureMask
	ForbiddenFeatures FeatureMask
}

type PathEdge struct {
	Subject   CertificateID
	Issuer    CertificateID
	Algorithm Algorithm
}

type AnchorGroup struct {
	ID                GroupID
	Anchors           []CertificateID
	IntroducedBy      UpdateID
	RetiredBy         UpdateID
	RequiredFeatures  FeatureMask
	ForbiddenFeatures FeatureMask
}

type Update struct {
	ID               UpdateID
	DependsOn        []UpdateID
	RetireAlgorithms []Algorithm
}

type Target struct {
	ID      TargetID
	Leaf    CertificateID
	Purpose Purpose
}

type ClientPolicy struct {
	RequiredFeatures  FeatureMask
	ForbiddenFeatures FeatureMask
	AllowedMasks      []FeatureMask
}

type MigrationSpec struct {
	Certificates      []Certificate
	Edges             []Edge
	AnchorGroups      []AnchorGroup
	Updates           []Update
	InitialAlgorithms []Algorithm
	BannedKeys        []KeyID
	Targets           []Target
	ClientPolicy      ClientPolicy
}

type Budget struct {
	MaxTransitions int
}

type Options struct {
	Budget Budget
}

type Status string

const (
	StatusSuccess        Status = "success"
	StatusFailed         Status = "failed"
	StatusBudgetExceeded Status = "budget_exceeded"
	StatusInvalidSpec    Status = "invalid_spec"
)

type FailureReason string

const (
	ReasonNoCompliantPath FailureReason = "no_compliant_path"
	ReasonBannedAnchor    FailureReason = "banned_anchor"
)

type RejectReason string

const (
	RejectPurpose           RejectReason = "purpose_rejected"
	RejectAlgorithmRetired  RejectReason = "algorithm_retired"
	RejectClientFeature     RejectReason = "client_feature_rejected"
	RejectCertificateReused RejectReason = "certificate_reused"
	RejectBannedAnchor      RejectReason = "banned_anchor"
	RejectNoIssuerEdge      RejectReason = "no_issuer_edge"
	RejectNoActiveAnchor    RejectReason = "no_active_anchor"
)

type IndexRange struct {
	First uint32
	Last  uint32
}

type CoverageEntry struct {
	PathID     uint32
	PairRanges []IndexRange
	Path       []PathEdge
}

type TargetCoverage struct {
	Target  TargetID
	Entries []CoverageEntry
}

type CoverageCertificate struct {
	StateCount  uint32
	ClientCount uint32
	States      []ReleaseState
	Clients     []FeatureMask
	Targets     []TargetCoverage
}

type RejectedEdge struct {
	Edge   PathEdge
	Reason RejectReason
}

type TruncationNode struct {
	Index          uint32
	Parent         uint32
	Certificate    CertificateID
	Children       []uint32
	RejectedEdges  []RejectedEdge
	TerminalReason RejectReason
}

type TruncationSet struct {
	Leaf                CertificateID
	Purpose             Purpose
	Client              FeatureMask
	AvailableAlgorithms []Algorithm
	ActiveAnchors       []CertificateID
	BannedKeyIDs        []KeyID
	Nodes               []TruncationNode
}

type FailureProof struct {
	Reason              FailureReason
	StateIndex          uint32
	State               ReleaseState
	Client              FeatureMask
	Target              Target
	AvailableAlgorithms []Algorithm
	ActiveAnchorGroups  []GroupID
	ActiveAnchors       []CertificateID
	BannedAnchors       []CertificateID
	TruncatedSet        *TruncationSet
}

type Report struct {
	Status      Status
	States      []ReleaseState
	Clients     []FeatureMask
	Transitions int
	Coverage    *CoverageCertificate
	Failure     *FailureProof
}
