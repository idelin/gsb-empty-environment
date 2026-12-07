#include "pef_reloc.hpp"
#include "pef_detail.hpp"

#include <string>

namespace pef::detail {

namespace {

// Masked opcode dispatch table: index = firstChunk >> 9 (top 7 bits).
// Values are the kPEFReloc* enumerants from PEFBinaryFormat.h; 0xFF is the
// undefined-opcode sentinel.
constexpr std::uint8_t kOpcodeTable[128] = {
    // 0x00..0x1F: RelocBySectDWithSkip (don't-care low bits).
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip, kRelocBySectDWithSkip, kRelocBySectDWithSkip,
    kRelocBySectDWithSkip,
    // 0x20..0x27: RelocRun group.
    kRelocBySectC, kRelocBySectD, kRelocTVector12, kRelocTVector8,
    kRelocVTable8, kRelocImportRun, kRelocUndefined, kRelocUndefined,
    // 0x28..0x2F: undefined.
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    // 0x30..0x33: RelocSmIndex group; 0x34..0x3F undefined.
    kRelocSmByImport, kRelocSmSetSectC, kRelocSmSetSectD, kRelocSmBySection,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    // 0x40..0x47: RelocIncrPosition.
    kRelocIncrPosition, kRelocIncrPosition, kRelocIncrPosition,
    kRelocIncrPosition, kRelocIncrPosition, kRelocIncrPosition,
    kRelocIncrPosition, kRelocIncrPosition,
    // 0x48..0x4F: RelocSmRepeat.
    kRelocSmRepeat, kRelocSmRepeat, kRelocSmRepeat, kRelocSmRepeat,
    kRelocSmRepeat, kRelocSmRepeat, kRelocSmRepeat, kRelocSmRepeat,
    // 0x50..0x53: SetPosition / LgByImport.
    kRelocSetPosition, kRelocSetPosition, kRelocLgByImport, kRelocLgByImport,
    // 0x54..0x57: undefined.
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    // 0x58..0x5B: LgRepeat / LgSetOrBySection.
    kRelocLgRepeat, kRelocLgRepeat, kRelocLgSetOrBySection,
    kRelocLgSetOrBySection,
    // 0x5C..0x7F: undefined.
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
    kRelocUndefined, kRelocUndefined, kRelocUndefined, kRelocUndefined,
};

class RelocVM {
public:
    explicit RelocVM(const RelocStreamContext& ctx) : ctx_(ctx) {}

    RelocStreamStats run() {
        stats_.relocHeaderIndex = ctx_.relocHeaderIndex;
        stats_.targetSectionIndex = ctx_.targetSectionIndex;
        execRange(0, ctx_.chunkCount, /*depth=*/0);
        stats_.completed = !aborted_;
        return stats_;
    }

private:
    const RelocStreamContext& ctx_;
    std::vector<Alert>& alerts_ = *ctx_.alerts;
    const ScanOptions& opt_ = *ctx_.options;
    RelocStreamStats stats_;

    std::uint64_t cursor_ = 0;
    std::uint32_t sectC_ = 0;
    std::uint32_t sectD_ = 0;
    bool aborted_ = false;
    std::uint64_t steps_ = 0;

    std::uint64_t chunkLoaderOffset(std::uint64_t chunkIndex) const {
        return static_cast<std::uint64_t>(ctx_.relocAreaOffset) +
               static_cast<std::uint64_t>(ctx_.streamFirstOffset) +
               chunkIndex * 2ull;
    }

    std::uint64_t absoluteContainerOffset(std::uint64_t chunkIndex) const {
        return static_cast<std::uint64_t>(ctx_.loaderContainerOffset) +
               chunkLoaderOffset(chunkIndex);
    }

    bool fetchChunk(std::uint64_t index, std::uint16_t& chunk) {
        const std::uint64_t off = chunkLoaderOffset(index);
        if (off + 2 > ctx_.loaderSize) {
            add(AlertCode::RelocTruncatedInstruction, AlertSeverity::Error,
                "Relocation chunk is truncated past the loader section",
                absoluteContainerOffset(index), index);
            aborted_ = true;
            return false;
        }
        chunk = detail::be16(ctx_.loaderBytes + off);
        ++stats_.chunksDecoded;
        return true;
    }

    void add(AlertCode code, AlertSeverity severity, std::string message,
             std::uint64_t locationOffset, std::uint64_t detail = 0) {
        detail::addAlert(alerts_,
                        detail::makeAlert(code, severity, std::move(message),
                                          ctx_.targetSectionIndex,
                                          locationOffset, detail));
        aborted_ = true;
    }

    bool budgetStep(std::uint64_t locationOffset) {
        if (++steps_ > opt_.maxRelocDecodeSteps) {
            add(AlertCode::RelocRepeatBudgetExhausted, AlertSeverity::Critical,
                "Relocation bytecode exceeds the bounded decode budget "
                "(repeat-count exhaustion / runaway loop)",
                locationOffset, steps_);
            return false;
        }
        return true;
    }

    // Simulate one 4-byte relocation write at the current cursor and advance.
    bool writeWord(std::uint64_t locationOffset) {
        if (stats_.writeActions >= opt_.maxRelocWriteActions) {
            add(AlertCode::RelocRepeatBudgetExhausted, AlertSeverity::Critical,
                "Relocation expansion exceeds the bounded write-action budget "
                "(repeat-count exhaustion)",
                locationOffset, stats_.writeActions);
            return false;
        }
        if (cursor_ + 4ull > static_cast<std::uint64_t>(ctx_.targetTotalSize)) {
            add(AlertCode::RelocWriteOutOfSection, AlertSeverity::Error,
                "Relocation write offset is outside the target section extent",
                locationOffset, cursor_);
            return false;
        }
        ++stats_.writeActions;
        cursor_ += 4;
        return true;
    }

    bool moveCursor(std::uint64_t delta, std::uint64_t locationOffset) {
        const std::uint64_t next = cursor_ + delta;
        if (next > static_cast<std::uint64_t>(ctx_.targetTotalSize)) {
            add(AlertCode::RelocCursorOutOfSection, AlertSeverity::Error,
                "Relocation position cursor moves past the target section extent",
                locationOffset, next);
            return false;
        }
        cursor_ = next;
        return true;
    }

    bool checkSectionIndex(std::uint32_t index, std::uint64_t locationOffset) {
        if (index >= ctx_.sectionCount) {
            add(AlertCode::RelocSectionIndexOutOfRange, AlertSeverity::Error,
                "Relocation references a target section number outside "
                "[0, sectionCount)",
                locationOffset, index);
            return false;
        }
        return true;
    }

    bool checkImportIndex(std::uint32_t index, std::uint64_t locationOffset) {
        if (index >= ctx_.importedSymbolCount) {
            add(AlertCode::RelocImportIndexOutOfRange, AlertSeverity::Error,
                "Relocation references an imported symbol index outside "
                "[0, totalImportedSymbolCount)",
                locationOffset, index);
            return false;
        }
        return true;
    }

    // Decode and execute the chunk range [startChunk, startChunk+countChunks).
    // `depth` is 0 for the stream body and 1 while replaying a repeat block
    // (nested repeats are forbidden by the PEF relocation spec).
    void execRange(std::uint64_t startChunk, std::uint64_t countChunks,
                   int depth) {
        std::uint64_t p = startChunk;
        const std::uint64_t end = startChunk + countChunks;

        while (p < end && !aborted_) {
            const std::uint64_t location = absoluteContainerOffset(p);
            if (!budgetStep(location)) return;

            std::uint16_t chunk = 0;
            if (!fetchChunk(p, chunk)) return;

            const std::uint8_t opcode7 = static_cast<std::uint8_t>(chunk >> 9);
            const std::uint8_t op = kOpcodeTable[opcode7];

            switch (op) {
                case kRelocBySectDWithSkip: {
                    // |00| skipCount(8) | relocCount(6)|
                    const std::uint32_t skipCount = (chunk >> 6) & 0xFFu;
                    const std::uint32_t relocCount = chunk & 0x3Fu;
                    if (!moveCursor(static_cast<std::uint64_t>(skipCount) * 4u,
                                    location)) {
                        return;
                    }
                    for (std::uint32_t i = 0; i < relocCount && !aborted_; ++i) {
                        if (!writeWord(location)) return;
                    }
                    p += 1;
                    break;
                }

                case kRelocBySectC:
                case kRelocBySectD:
                case kRelocTVector12:
                case kRelocTVector8:
                case kRelocVTable8:
                case kRelocImportRun: {
                    // RelocRun group: |010| subop(4) | runLength-1 (9)|.
                    const std::uint32_t subop = (chunk >> 9) & 0x0Fu;
                    const std::uint32_t runLength = (chunk & 0x1FFu) + 1u;
                    if (op == kRelocBySectC && !checkSectionIndex(sectC_, location))
                        return;
                    if (op == kRelocBySectD && !checkSectionIndex(sectD_, location))
                        return;
                    // ImportRun consumes consecutive imported symbols; the
                    // instruction carries no index operand, so only the write
                    // cursor is safety-checked here.
                    (void)subop;
                    for (std::uint32_t i = 0; i < runLength && !aborted_; ++i) {
                        if (!writeWord(location)) return;
                    }
                    p += 1;
                    break;
                }

                case kRelocSmByImport:
                case kRelocSmSetSectC:
                case kRelocSmSetSectD:
                case kRelocSmBySection: {
                    // RelocSmIndex group: |011| subop(4) | index(9)|.
                    const std::uint32_t subop = (chunk >> 9) & 0x0Fu;
                    const std::uint32_t index = chunk & 0x1FFu;
                    if (op == kRelocSmByImport) {
                        if (!checkImportIndex(index, location)) return;
                        if (!writeWord(location)) return;
                    } else if (op == kRelocSmSetSectC) {
                        if (!checkSectionIndex(index, location)) return;
                        sectC_ = index;
                    } else if (op == kRelocSmSetSectD) {
                        if (!checkSectionIndex(index, location)) return;
                        sectD_ = index;
                    } else {  // kRelocSmBySection
                        if (!checkSectionIndex(index, location)) return;
                        if (!writeWord(location)) return;
                    }
                    (void)subop;
                    p += 1;
                    break;
                }

                case kRelocIncrPosition: {
                    // |1000| offset-1 (12 bits); actual offset = field + 1.
                    const std::uint32_t offset = (chunk & 0xFFFu) + 1u;
                    if (!moveCursor(offset, location)) return;
                    p += 1;
                    break;
                }

                case kRelocSmRepeat: {
                    if (depth > 0) {
                        add(AlertCode::RelocNestedRepeat, AlertSeverity::Error,
                            "Relocation repeat blocks must not be nested",
                            location, chunk);
                        return;
                    }
                    // |1001| chunkCount-1 (4) | repeatCount-1 (8)|.
                    const std::uint32_t chunkCount = ((chunk >> 8) & 0x0Fu) + 1u;
                    const std::uint64_t repeatCount =
                        static_cast<std::uint64_t>((chunk & 0xFFu) + 1u);
                    if (!handleRepeat(p, chunkCount, repeatCount, /*twoChunks=*/false,
                                     location)) {
                        return;
                    }
                    p += 1;
                    break;
                }

                case kRelocSetPosition: {
                    // Two chunks: |101000| offset high (10) | offset low (16)|.
                    if (p + 1 >= end) {
                        add(AlertCode::RelocTruncatedInstruction,
                            AlertSeverity::Error,
                            "RelocSetPosition is missing its second chunk",
                            location);
                        return;
                    }
                    std::uint16_t second = 0;
                    if (!fetchChunk(p + 1, second)) return;
                    const std::uint32_t fullOffset =
                        ((static_cast<std::uint32_t>(chunk) & 0x03FFu) << 16) |
                        static_cast<std::uint32_t>(second);
                    if (!moveCursor(fullOffset, location)) return;
                    p += 2;
                    break;
                }

                case kRelocLgByImport: {
                    // Two chunks: |101001| index high (10) | index low (16)|.
                    if (p + 1 >= end) {
                        add(AlertCode::RelocTruncatedInstruction,
                            AlertSeverity::Error,
                            "RelocLgByImport is missing its second chunk",
                            location);
                        return;
                    }
                    std::uint16_t second = 0;
                    if (!fetchChunk(p + 1, second)) return;
                    const std::uint32_t index =
                        ((static_cast<std::uint32_t>(chunk) & 0x03FFu) << 16) |
                        static_cast<std::uint32_t>(second);
                    if (!checkImportIndex(index, location)) return;
                    if (!writeWord(location)) return;
                    p += 2;
                    break;
                }

                case kRelocLgRepeat: {
                    if (depth > 0) {
                        add(AlertCode::RelocNestedRepeat, AlertSeverity::Error,
                            "Relocation repeat blocks must not be nested",
                            location, chunk);
                        return;
                    }
                    // Two chunks: |101100| chunkCount-1 (4) | rpt high (6)|
                    // then repeat count low (16).  Stored repeat count is the
                    // actual value (up to 0x003FFFFF).
                    if (p + 1 >= end) {
                        add(AlertCode::RelocTruncatedInstruction,
                            AlertSeverity::Error,
                            "RelocLgRepeat is missing its second chunk",
                            location);
                        return;
                    }
                    std::uint16_t second = 0;
                    if (!fetchChunk(p + 1, second)) return;
                    const std::uint32_t chunkCount =
                        ((static_cast<std::uint32_t>(chunk) >> 6) & 0x0Fu) + 1u;
                    const std::uint64_t repeatCount =
                        ((static_cast<std::uint64_t>(chunk) & 0x003Fu) << 16) |
                        static_cast<std::uint64_t>(second);
                    if (!handleRepeat(p, chunkCount, repeatCount, /*twoChunks=*/true,
                                     location)) {
                        return;
                    }
                    p += 2;
                    break;
                }

                case kRelocLgSetOrBySection: {
                    // Two chunks: |101101| subop (4) | index high (6)|
                    // then index low (16).  subop 0 = BySection, 1 = SetSectC,
                    // 2 = SetSectD.
                    if (p + 1 >= end) {
                        add(AlertCode::RelocTruncatedInstruction,
                            AlertSeverity::Error,
                            "RelocLgSetOrBySection is missing its second chunk",
                            location);
                        return;
                    }
                    std::uint16_t second = 0;
                    if (!fetchChunk(p + 1, second)) return;
                    const std::uint32_t subop =
                        (static_cast<std::uint32_t>(chunk) >> 6) & 0x0Fu;
                    const std::uint32_t index =
                        ((static_cast<std::uint32_t>(chunk) & 0x003Fu) << 16) |
                        static_cast<std::uint32_t>(second);
                    if (subop == 0) {  // RelocLgBySection
                        if (!checkSectionIndex(index, location)) return;
                        if (!writeWord(location)) return;
                    } else if (subop == 1) {  // RelocLgSetSectC
                        if (!checkSectionIndex(index, location)) return;
                        sectC_ = index;
                    } else if (subop == 2) {  // RelocLgSetSectD
                        if (!checkSectionIndex(index, location)) return;
                        sectD_ = index;
                    } else {
                        add(AlertCode::RelocUnknownOpcode, AlertSeverity::Error,
                            "RelocLgSetOrBySection has an invalid subopcode",
                            location, subop);
                        return;
                    }
                    p += 2;
                    break;
                }

                case kRelocUndefined:
                default:
                    add(AlertCode::RelocUnknownOpcode, AlertSeverity::Error,
                        "Illegal or undefined relocation opcode",
                        location, static_cast<std::uint64_t>(chunk));
                    return;
            }
        }
    }

    // Handle SmRepeat/LgRepeat: the `chunkCount` chunks immediately preceding
    // the repeat instruction form the repeated block.  The block is
    // over-approximated by re-executing it `repeatCount` times with the same
    // cursor state; all work is fuel bounded.
    bool handleRepeat(std::uint64_t repeatChunkPos, std::uint32_t chunkCount,
                      std::uint64_t repeatCount, bool /*twoChunks*/,
                      std::uint64_t location) {
        if (repeatChunkPos < static_cast<std::uint64_t>(chunkCount)) {
            add(AlertCode::RelocRepeatBlockUnderflow, AlertSeverity::Error,
                "Repeat instruction requests more preceding chunks than exist "
                "in the relocation stream",
                location, chunkCount);
            return false;
        }
        if (chunkCount > 16) {
            add(AlertCode::RelocRepeatBlockUnderflow, AlertSeverity::Error,
                "Repeat block chunk count exceeds the PEF limit of 16",
                location, chunkCount);
            return false;
        }
        if (stats_.repeatReplays >= opt_.maxRelocDecodeSteps) {
            add(AlertCode::RelocRepeatBudgetExhausted, AlertSeverity::Critical,
                "Repeat expansion budget already exhausted", location,
                stats_.repeatReplays);
            return false;
        }

        const std::uint64_t blockStart = repeatChunkPos - chunkCount;
        for (std::uint64_t iteration = 0; iteration < repeatCount; ++iteration) {
            if (aborted_) return false;
            if (steps_ >= opt_.maxRelocDecodeSteps ||
                stats_.writeActions >= opt_.maxRelocWriteActions) {
                add(AlertCode::RelocRepeatBudgetExhausted, AlertSeverity::Critical,
                    "RelocLgRepeat/RelocSmRepeat count drives expansion past "
                    "the safety budget (repeat-count exhaustion)",
                    location, repeatCount);
                return false;
            }
            ++stats_.repeatReplays;
            execRange(blockStart, chunkCount, /*depth=*/1);
            if (aborted_) return false;
        }
        return true;
    }
};

}  // namespace

RelocStreamStats analyzeRelocStream(const RelocStreamContext& context) {
    RelocVM vm(context);
    return vm.run();
}

}  // namespace pef::detail
