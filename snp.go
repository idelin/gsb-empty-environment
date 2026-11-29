package isis

import (
	"fmt"
	"sort"
)

// SNPEntry is the per-LSP summary carried by CSNPs and PSNPs.
type SNPEntry struct {
	LSPID             LSPID
	SeqNum            uint32
	RemainingLifetime uint16
	Checksum          uint16
}

// EntryFromLSP builds the summary entry for an LSP.
func EntryFromLSP(lsp LSP) SNPEntry {
	return SNPEntry{
		LSPID:             lsp.LSPID,
		SeqNum:            lsp.SeqNum,
		RemainingLifetime: lsp.RemainingLifetime,
		Checksum:          lsp.Checksum,
	}
}

// IsPurge reports whether the summary denotes a zero-lifetime LSP.
func (e SNPEntry) IsPurge() bool {
	return e.RemainingLifetime == 0
}

// CSNP is a complete sequence-number PDU: a full local LSDB summary.
type CSNP struct {
	Level   Level
	Entries []SNPEntry
}

// PSNP is a partial sequence-number PDU: a requested/updated subset.
type PSNP struct {
	Level   Level
	Entries []SNPEntry
}

// NewCSNP summarizes LSDB contents into a sorted CSNP.
func NewCSNP(level Level, lsps []LSP) CSNP {
	entries := make([]SNPEntry, 0, len(lsps))
	for _, lsp := range lsps {
		entries = append(entries, EntryFromLSP(lsp))
	}
	sortSNPEntries(entries)
	return CSNP{Level: level, Entries: entries}
}

// NewPSNP builds a sorted partial summary from the supplied entries.
func NewPSNP(level Level, entries []SNPEntry) PSNP {
	out := append([]SNPEntry(nil), entries...)
	sortSNPEntries(out)
	return PSNP{Level: level, Entries: out}
}

// Validate checks level and duplicate consistency.
func (c CSNP) Validate() error {
	return validateSNPEntries(c.Level, c.Entries)
}

// Validate checks level and duplicate consistency.
func (p PSNP) Validate() error {
	return validateSNPEntries(p.Level, p.Entries)
}

func validateSNPEntries(level Level, entries []SNPEntry) error {
	if !level.Valid() {
		return fmt.Errorf("%w: %d", ErrLevelMismatch, level)
	}
	seen := make(map[LSPID]SNPEntry, len(entries))
	for _, entry := range entries {
		if previous, ok := seen[entry.LSPID]; ok {
			if previous.SeqNum != entry.SeqNum || previous.Checksum != entry.Checksum {
				return fmt.Errorf("%w: conflicting SNP entries for %s", ErrInvalidLSP, entry.LSPID)
			}
			continue
		}
		seen[entry.LSPID] = entry
	}
	return nil
}

func sortSNPEntries(entries []SNPEntry) {
	sort.Slice(entries, func(i, j int) bool {
		if cmp := entries[i].LSPID.Compare(entries[j].LSPID); cmp != 0 {
			return cmp < 0
		}
		return entries[i].SeqNum < entries[j].SeqNum
	})
}
