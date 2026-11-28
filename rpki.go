// Package rpki is a convenience facade over the rov, rtr, and aspa packages.
// Import the subpackages directly when a smaller dependency surface is
// preferred.
package rpki

import (
	"prescreen.local/ps-8c44743dd3/aspa"
	"prescreen.local/ps-8c44743dd3/rov"
	"prescreen.local/ps-8c44743dd3/rtr"
)

type (
	ROA       = rov.ROA
	ROVTable  = rov.Table
	ROVResult = rov.Result

	PDU          = rtr.PDU
	PrefixPDU    = rtr.PrefixPDU
	ASPA         = rtr.ASPAPDU
	ASPAPDU      = rtr.ASPAPDU
	Snapshot     = rtr.Snapshot
	Synchronizer = rtr.Synchronizer
	PrefixRecord = rtr.PrefixRecord
	ASPARecord   = rtr.ASPARecord

	ASPATable       = aspa.Table
	ASPAResult      = aspa.Result
	Relation        = aspa.Relation
	ASPARecordInput = aspa.Record
	ASPSegment      = aspa.Segment
	ASPSegmentType  = aspa.SegmentType
	ASPAOutcome     = aspa.Outcome
	Authorization   = aspa.Authorization
)

const (
	ROVNotFound = rov.NotFound
	ROVValid    = rov.Valid
	ROVInvalid  = rov.Invalid

	ASPAUnknown = aspa.Unknown
	ASPAValid   = aspa.Valid
	ASPAInvalid = aspa.Invalid

	FromCustomer = aspa.FromCustomer
	FromPeer     = aspa.FromPeer
	FromProvider = aspa.FromProvider

	ASSequence       = aspa.ASSequence
	ASSet            = aspa.ASSet
	ASConfedSequence = aspa.ASConfedSequence
	ASConfedSet      = aspa.ASConfedSet

	SerialNotify  = rtr.TypeSerialNotify
	SerialQuery   = rtr.TypeSerialQuery
	ResetQuery    = rtr.TypeResetQuery
	CacheResponse = rtr.TypeCacheResponse
	IPv4Prefix    = rtr.TypeIPv4Prefix
	IPv6Prefix    = rtr.TypeIPv6Prefix
	EndOfData     = rtr.TypeEndOfData
	CacheReset    = rtr.TypeCacheReset
	ErrorReport   = rtr.TypeErrorReport
	PDUASPA       = rtr.TypeASPA
)

var (
	NewROVTable     = rov.NewTable
	NewSynchronizer = rtr.NewSynchronizer
	NewASPATable    = aspa.NewTable
	DecodePDU       = rtr.DecodePDU
	EncodePDU       = rtr.EncodePDU
	NewIPv4Prefix   = rtr.NewIPv4Prefix
	NewIPv6Prefix   = rtr.NewIPv6Prefix
	NewASPA         = rtr.NewASPA
)
