#ifndef PEF_SECURITY_RELOC_HPP
#define PEF_SECURITY_RELOC_HPP

#include "pef_security/pef.hpp"

#include <cstdint>
#include <vector>

namespace pef::detail {

struct RelocStreamContext {
    const std::uint8_t* loaderBytes = nullptr;
    std::size_t loaderSize = 0;

    std::uint32_t loaderContainerOffset = 0;  // Absolute container offset of loader data.
    std::uint32_t relocAreaOffset = 0;         // PEFLoaderInfoHeader.relocInstrOffset.
    std::uint32_t streamFirstOffset = 0;       // PEFLoaderRelocationHeader.firstRelocOffset.
    std::uint32_t chunkCount = 0;              // PEFLoaderRelocationHeader.relocCount.

    std::uint32_t relocHeaderIndex = 0;
    std::uint32_t targetSectionIndex = 0;      // Relocation header sectionIndex.
    std::uint32_t targetTotalSize = 0;         // Section totalLength bound for writes.
    std::uint32_t sectionCount = 0;
    std::uint32_t importedSymbolCount = 0;

    const ScanOptions* options = nullptr;
    std::vector<Alert>* alerts = nullptr;
};

// Abstract interpretation of one PEF relocation chunk stream.  The execution
// is an over-approximate, fuel-bounded simulation: it tracks the relocation
// cursor and validates every section/import index and every 4-byte write
// against the target section extent.  Never executes machine code.
RelocStreamStats analyzeRelocStream(const RelocStreamContext& context);

}  // namespace pef::detail

#endif  // PEF_SECURITY_RELOC_HPP
