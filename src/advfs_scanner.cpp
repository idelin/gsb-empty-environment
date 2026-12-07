// advfs_scanner.cpp - core parsing and vulnerability detection engine.

#include "advfs/advfs.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <limits>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace advfs {

using namespace layout;

// ---------------------------------------------------------------------------
// Code metadata
// ---------------------------------------------------------------------------

const char* tableKindName(TableKind kind) {
    switch (kind) {
        case TableKind::Volume: return "VOL";
        case TableKind::Rbmt:   return "RBMT";
        case TableKind::Bmt:    return "BMT";
        case TableKind::Sbm:    return "SBM";
    }
    return "?";
}

const char* severityName(Severity severity) {
    switch (severity) {
        case Severity::Info:     return "INFO";
        case Severity::Warning:  return "WARNING";
        case Severity::Error:    return "ERROR";
        case Severity::Critical: return "CRITICAL";
    }
    return "?";
}

const char* findingCodeName(FindingCode code) {
    switch (code) {
        case FindingCode::Ok:                        return "OK";
        case FindingCode::ImageTooShort:             return "IMAGE_TOO_SHORT";
        case FindingCode::BadMagic:                 return "BAD_MAGIC";
        case FindingCode::BadPageSize:              return "BAD_PAGE_SIZE";
        case FindingCode::TablePagesTruncated:      return "TABLE_PAGES_TRUNCATED";
        case FindingCode::McidOutOfRange:           return "MCID_OUT_OF_RANGE";
        case FindingCode::McidSelfReference:       return "MCID_SELF_REFERENCE";
        case FindingCode::McellChainCycle:         return "MCELL_CHAIN_CYCLE";
        case FindingCode::McellPayloadLenInvalid:  return "MCELL_PAYLOAD_LEN_INVALID";
        case FindingCode::BsmrtLenZero:            return "BSMRT_LEN_ZERO";
        case FindingCode::BsmrtLenUnaligned:        return "BSMRT_LEN_UNALIGNED";
        case FindingCode::BsmrtRecordOverrun:       return "BSMRT_RECORD_OVERRUN";
        case FindingCode::BsmrtRecordTruncated:     return "BSMRT_RECORD_TRUNCATED";
        case FindingCode::BsrLogicalPageNotMonotonic:
                                                    return "BSR_LOGICAL_PAGE_NOT_MONOTONIC";
        case FindingCode::ExtentPhysicalWrap:       return "EXTENT_PHYSICAL_WRAP";
        case FindingCode::ExtentOutOfVolume:        return "EXTENT_OUT_OF_VOLUME";
        case FindingCode::SbmXorMismatch:           return "SBM_XOR_MISMATCH";
        case FindingCode::SbmBlockFreeButReferenced:
                                                    return "SBM_BLOCK_FREE_BUT_REFERENCED";
        case FindingCode::BlockAlias:               return "BLOCK_ALIAS";
        case FindingCode::ReadFailed:               return "READ_FAILED";
    }
    return "UNKNOWN";
}

bool findingCodeFromName(const std::string& name, FindingCode& out) {
    static const struct Pair { const char* name; FindingCode code; } kTable[] = {
        {"IMAGE_TOO_SHORT", FindingCode::ImageTooShort},
        {"BAD_MAGIC", FindingCode::BadMagic},
        {"BAD_PAGE_SIZE", FindingCode::BadPageSize},
        {"TABLE_PAGES_TRUNCATED", FindingCode::TablePagesTruncated},
        {"MCID_OUT_OF_RANGE", FindingCode::McidOutOfRange},
        {"MCID_SELF_REFERENCE", FindingCode::McidSelfReference},
        {"MCELL_CHAIN_CYCLE", FindingCode::McellChainCycle},
        {"MCELL_PAYLOAD_LEN_INVALID", FindingCode::McellPayloadLenInvalid},
        {"BSMRT_LEN_ZERO", FindingCode::BsmrtLenZero},
        {"BSMRT_LEN_UNALIGNED", FindingCode::BsmrtLenUnaligned},
        {"BSMRT_RECORD_OVERRUN", FindingCode::BsmrtRecordOverrun},
        {"BSMRT_RECORD_TRUNCATED", FindingCode::BsmrtRecordTruncated},
        {"BSR_LOGICAL_PAGE_NOT_MONOTONIC", FindingCode::BsrLogicalPageNotMonotonic},
        {"EXTENT_PHYSICAL_WRAP", FindingCode::ExtentPhysicalWrap},
        {"EXTENT_OUT_OF_VOLUME", FindingCode::ExtentOutOfVolume},
        {"SBM_XOR_MISMATCH", FindingCode::SbmXorMismatch},
        {"SBM_BLOCK_FREE_BUT_REFERENCED", FindingCode::SbmBlockFreeButReferenced},
        {"BLOCK_ALIAS", FindingCode::BlockAlias},
        {"READ_FAILED", FindingCode::ReadFailed},
    };
    for (const auto& pair : kTable) {
        if (name == pair.name) {
            out = pair.code;
            return true;
        }
    }
    return false;
}

Severity defaultSeverity(FindingCode code) {
    switch (code) {
        case FindingCode::ImageTooShort:
        case FindingCode::BadMagic:
        case FindingCode::BadPageSize:
        case FindingCode::TablePagesTruncated:
        case FindingCode::McidOutOfRange:
        case FindingCode::McellChainCycle:
        case FindingCode::BsmrtRecordOverrun:
        case FindingCode::ExtentPhysicalWrap:
        case FindingCode::SbmXorMismatch:
        case FindingCode::SbmBlockFreeButReferenced:
        case FindingCode::BlockAlias:
        case FindingCode::ReadFailed:
            return Severity::Critical;
        case FindingCode::McidSelfReference:
        case FindingCode::McellPayloadLenInvalid:
        case FindingCode::BsmrtLenZero:
        case FindingCode::BsmrtLenUnaligned:
        case FindingCode::BsmrtRecordTruncated:
        case FindingCode::BsrLogicalPageNotMonotonic:
        case FindingCode::ExtentOutOfVolume:
            return Severity::Error;
        case FindingCode::Ok:
            return Severity::Info;
    }
    return Severity::Error;
}

// ---------------------------------------------------------------------------
// Finding helpers
// ---------------------------------------------------------------------------

void Finding::addText(const std::string& key, const std::string& value) {
    FindingDetail detail;
    detail.key = key;
    detail.is_number = false;
    detail.text = value;
    details.push_back(std::move(detail));
}

void Finding::addNumber(const std::string& key, std::uint64_t value) {
    FindingDetail detail;
    detail.key = key;
    detail.is_number = true;
    detail.number = value;
    details.push_back(std::move(detail));
}

const FindingDetail* Finding::findDetail(const std::string& key) const {
    for (const auto& detail : details) {
        if (detail.key == key) return &detail;
    }
    return nullptr;
}

std::string Finding::detailText(const std::string& key, const std::string& fallback) const {
    const FindingDetail* detail = findDetail(key);
    if (!detail) return fallback;
    if (detail->is_number) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%llu",
                      static_cast<unsigned long long>(detail->number));
        return buffer;
    }
    return detail->text;
}

std::uint64_t Finding::detailNumber(const std::string& key, std::uint64_t fallback) const {
    const FindingDetail* detail = findDetail(key);
    return (detail && detail->is_number) ? detail->number : fallback;
}

bool ScanResult::has(FindingCode code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) return true;
    }
    return false;
}

std::size_t ScanResult::count(FindingCode code) const {
    std::size_t total = 0;
    for (const Finding& finding : findings) {
        if (finding.code == code) ++total;
    }
    return total;
}

const Finding* ScanResult::find(FindingCode code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) return &finding;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Internal engine model
// ---------------------------------------------------------------------------

namespace {

struct TableView {
    const std::uint8_t* ptr = nullptr;
    std::size_t bytes = 0;
    std::uint32_t page_limit = 0; // Pages used for MCId range validation.
};

struct ParsedRecord {
    std::uint32_t index = 0;
    std::uint32_t type = 0;
    std::uint32_t offset = 0; // Byte offset of the record inside the payload.
    std::uint32_t b_cnt = 0;
    std::uint64_t bf_id = 0;
    bool attr_active = false;
    bool has_attr = false;
    std::vector<ExtentInfo> extents;
};

struct ParsedMcell {
    TableKind table = TableKind::Bmt;
    std::uint32_t page = 0;
    std::uint32_t slot = 0;
    std::uint32_t mcid = 0;
    std::uint32_t next_mcid = kMcidEnd;
    std::uint32_t tag = kTagFree;
    std::uint32_t flags = 0;
    std::uint32_t bsmrt_bytes = 0;
    bool allocated = false;
    std::vector<ParsedRecord> records;
};

struct SbmModel {
    std::uint32_t ordinal = 0;
    const std::uint8_t* page = nullptr;
    std::uint32_t stored_xor = 0;
    std::uint32_t computed_xor = 0;
    bool xor_ok = false;
    std::uint32_t bit_count = 0;
    std::uint32_t bitmap_bytes = 0;
};

struct OwnedRange {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0; // exclusive
    std::uint64_t bf_id = 0;
    ExtentInfo extent;
};

std::string hexU32(std::uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(value));
    return buffer;
}

std::string hexU64(std::uint64_t value) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%016llX",
                  static_cast<unsigned long long>(value));
    return buffer;
}

std::uint32_t xorBitmapWords(const std::uint8_t* bitmap) {
    std::uint32_t checksum = 0;
    for (std::uint32_t word = 0; word < kSbmBitmapCapBytes / 4u; ++word) {
        checksum ^= loadLe32(bitmap + word * 4u);
    }
    return checksum;
}

std::uint32_t popcount32(std::uint32_t value) {
    std::uint32_t count = 0;
    while (value != 0) {
        value &= value - 1u;
        ++count;
    }
    return count;
}

int ctz32(std::uint32_t value) {
    int index = 0;
    while ((value & 1u) == 0u) {
        value >>= 1;
        ++index;
    }
    return index;
}

void addContainerTruncation(ScanResult& result, TableKind kind,
                           std::uint32_t start_page, std::uint32_t declared_pages,
                           std::uint32_t available_pages) {
    Finding finding;
    finding.code = FindingCode::TablePagesTruncated;
    finding.severity = defaultSeverity(finding.code);
    finding.code_name = findingCodeName(finding.code);
    std::ostringstream message;
    message << tableKindName(kind) << " table at absolute page " << start_page
            << " declares " << declared_pages << " page(s) but only "
            << available_pages << " full 8 KiB page(s) are present in the image";
    finding.message = message.str();
    finding.location.table = kind;
    finding.location.page = start_page;
    finding.addNumber("start_page", start_page);
    finding.addNumber("declared_pages", declared_pages);
    finding.addNumber("available_pages", available_pages);
    result.findings.push_back(std::move(finding));
}

class Engine {
public:
    Engine(const TableView& rbmt, const TableView& bmt, const TableView& sbm,
           std::uint64_t volume_blocks, std::uint32_t block_size,
           const ScanOptions& options, ScanResult& result)
        : rbmt_(rbmt), bmt_(bmt), sbm_(sbm), volume_blocks_(volume_blocks),
          block_size_(block_size), options_(options), result_(result) {}

    void run() {
        result_.stats.block_size = block_size_;
        result_.stats.volume_blocks = volume_blocks_;
        result_.stats.page_size = kPageSize;
        result_.stats.rbmt_pages = decodedPages(rbmt_);
        result_.stats.bmt_pages = decodedPages(bmt_);
        result_.stats.sbm_pages = decodedPages(sbm_);

        scanMcellTable(TableKind::Rbmt, rbmt_, rbMcells_);
        scanMcellTable(TableKind::Bmt, bmt_, bmMcells_);
        scanSbmTable(sbm_);
        validateExtents();
        resolveOwnershipAndBuildModel();
        checkSbmConsistency();
        checkBlockAliases();
        sortFindings();

        result_.stats.mcells_decoded =
            static_cast<std::uint32_t>(rbMcells_.size() + bmMcells_.size());
        result_.stats.records_decoded = recordsDecoded_;
        result_.stats.bit_files = static_cast<std::uint32_t>(bitFiles_.size());

        if (options_.build_model) {
            result_.bit_files = std::move(bitFiles_);
            result_.sbm_pages = sbmPageInfos_;
        }
        result_.ok = true;
    }

private:
    static std::uint32_t decodedPages(const TableView& view) {
        if (view.ptr == nullptr || view.bytes < kPageSize) return 0;
        std::uint32_t present = static_cast<std::uint32_t>(view.bytes / kPageSize);
        return std::min(present, view.page_limit == 0 ? present : view.page_limit);
    }

    SourceLocation location(TableKind table, std::uint32_t page, int slot = -1,
                            std::uint32_t mcid = 0, int record_index = -1,
                            std::uint32_t record_type = 0,
                            std::uint64_t block = 0, bool has_block = false) const {
        SourceLocation loc;
        loc.table = table;
        loc.page = page;
        loc.slot = slot;
        loc.mcid = mcid;
        loc.record_index = record_index;
        loc.record_type = record_type;
        loc.block = block;
        loc.has_block = has_block;
        return loc;
    }

    void addFinding(FindingCode code, SourceLocation loc, std::string message,
                    std::vector<FindingDetail> details = {}) {
        Finding finding;
        finding.code = code;
        finding.severity = defaultSeverity(code);
        finding.code_name = findingCodeName(code);
        finding.message = std::move(message);
        finding.location = loc;
        finding.details = std::move(details);
        result_.findings.push_back(std::move(finding));
    }

    static std::uint64_t mcellKey(TableKind table, std::uint32_t page,
                                  std::uint32_t slot) {
        return (static_cast<std::uint64_t>(static_cast<std::uint8_t>(table)) << 48) |
               (static_cast<std::uint64_t>(page) << 8) |
               static_cast<std::uint64_t>(slot);
    }

    // -----------------------------------------------------------------------
    // Mcell / bsMRT decoding
    // -----------------------------------------------------------------------

    void scanMcellTable(TableKind kind, const TableView& view,
                        std::vector<ParsedMcell>& mcells) {
        const std::uint32_t pages = decodedPages(view);
        mcells.assign(static_cast<std::size_t>(pages) * kMcellsPerPage, ParsedMcell{});

        for (std::uint32_t page = 0; page < pages; ++page) {
            const std::uint8_t* page_ptr = view.ptr + static_cast<std::size_t>(page) * kPageSize;

            for (std::uint32_t slot = 0; slot < kMcellsPerPage; ++slot) {
                const std::uint8_t* slot_ptr =
                    page_ptr + kTablePageHeaderBytes +
                    static_cast<std::size_t>(slot) * kMcellStride;
                ParsedMcell& mcell = mcells[static_cast<std::size_t>(page) * kMcellsPerPage + slot];
                mcell.table = kind;
                mcell.page = page;
                mcell.slot = slot;
                mcell.mcid = makeMcid(page, slot);
                mcell.next_mcid = loadLe32(slot_ptr + kMcellNextMcidOffset);
                mcell.tag = loadLe32(slot_ptr + kMcellTagOffset);
                mcell.flags = loadLe32(slot_ptr + kMcellFlagsOffset);
                mcell.bsmrt_bytes = loadLe32(slot_ptr + kMcellBsmrtBytesOffset);
                mcell.allocated = (mcell.tag != kTagFree);

                if (!mcell.allocated) continue;

                validateChainPointer(mcell, pages);
                decodeBsMrt(mcell, slot_ptr + kMcellPayloadOffset);
            }
        }

        detectChainCycles(kind, mcells, pages);
    }

    void validateChainPointer(const ParsedMcell& mcell, std::uint32_t table_pages) {
        const std::uint32_t next = mcell.next_mcid;
        if (next == kMcidEnd) return;

        const std::uint32_t target_page = mcidPage(next);
        const std::uint32_t target_slot = mcidSlot(next);
        SourceLocation loc = location(mcell.table, mcell.page,
                                      static_cast<int>(mcell.slot), mcell.mcid);

        if (target_page >= table_pages || target_slot >= kMcellsPerPage) {
            std::ostringstream message;
            message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                    << " s" << mcell.slot << " nextMCId=" << hexU32(next)
                    << " targets page " << target_page << " slot " << target_slot
                    << " outside table limit (pages=" << table_pages
                    << ", slots=" << kMcellsPerPage << ")";
            std::vector<FindingDetail> details;
            details.emplace_back(); details.back().key = "next_mcid";
            details.back().text = hexU32(next);
            details.emplace_back(); details.back().key = "target_page";
            details.back().is_number = true; details.back().number = target_page;
            details.emplace_back(); details.back().key = "target_slot";
            details.back().is_number = true; details.back().number = target_slot;
            details.emplace_back(); details.back().key = "table_pages";
            details.back().is_number = true; details.back().number = table_pages;
            addFinding(FindingCode::McidOutOfRange, loc, message.str(), std::move(details));
            return;
        }

        if (next == mcell.mcid) {
            std::ostringstream message;
            message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                    << " s" << mcell.slot << " nextMCId points to itself ("
                    << hexU32(next) << ")";
            std::vector<FindingDetail> details;
            details.emplace_back(); details.back().key = "next_mcid";
            details.back().text = hexU32(next);
            addFinding(FindingCode::McidSelfReference, loc, message.str(), std::move(details));
        }
    }

    void decodeBsMrt(ParsedMcell& mcell, const std::uint8_t* payload) {
        if (mcell.bsmrt_bytes > kMcellPayloadCap) {
            std::ostringstream message;
            message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                    << " s" << mcell.slot << " declares bsMRT length "
                    << mcell.bsmrt_bytes << " > payload cap " << kMcellPayloadCap;
            std::vector<FindingDetail> details;
            details.emplace_back(); details.back().key = "bsmrt_bytes";
            details.back().is_number = true; details.back().number = mcell.bsmrt_bytes;
            details.emplace_back(); details.back().key = "payload_cap";
            details.back().is_number = true; details.back().number = kMcellPayloadCap;
            addFinding(FindingCode::McellPayloadLenInvalid,
                       location(mcell.table, mcell.page, static_cast<int>(mcell.slot),
                                mcell.mcid),
                       message.str(), std::move(details));
        }

        const std::uint32_t array_len =
            std::min(mcell.bsmrt_bytes, kMcellPayloadCap);
        std::uint32_t pos = 0;
        std::uint32_t record_index = 0;

        while (pos < array_len) {
            if (static_cast<std::uint64_t>(pos) + kBsMrtHeaderSize > kMcellPayloadCap) {
                addFinding(FindingCode::BsmrtRecordTruncated,
                           location(mcell.table, mcell.page, static_cast<int>(mcell.slot),
                                    mcell.mcid, static_cast<int>(record_index)),
                           "bsMRT record header is truncated at Mcell payload end",
                           {numberDetail("offset", pos)});
                break;
            }

            const std::uint8_t* record = payload + pos;
            const std::uint32_t b_cnt = loadLe32(record + 0);
            const std::uint32_t b_type = loadLe32(record + 4);

            auto recordLoc = [&](FindingCode /*code*/) {
                return location(mcell.table, mcell.page, static_cast<int>(mcell.slot),
                               mcell.mcid, static_cast<int>(record_index), b_type);
            };

            if (b_cnt == 0) {
                std::ostringstream message;
                message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                        << " s" << mcell.slot << " bsMRT record #" << record_index
                        << " type=" << b_type << " has bCnt=0 at payload offset " << pos;
                addFinding(FindingCode::BsmrtLenZero, recordLoc(FindingCode::BsmrtLenZero),
                          message.str(),
                          {textDetail("record_type", std::to_string(b_type)),
                           numberDetail("offset", pos),
                           numberDetail("record_index", record_index)});
                break;
            }

            if (b_cnt % 4u != 0u) {
                std::ostringstream message;
                message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                        << " s" << mcell.slot << " bsMRT record #" << record_index
                        << " bCnt=" << b_cnt << " is not 4-byte aligned (offset "
                        << pos << ")";
                addFinding(FindingCode::BsmrtLenUnaligned,
                          recordLoc(FindingCode::BsmrtLenUnaligned), message.str(),
                          {textDetail("record_type", std::to_string(b_type)),
                           numberDetail("b_cnt", b_cnt),
                           numberDetail("offset", pos)});
                break;
            }

            if (b_cnt < kBsMrtHeaderSize) {
                addFinding(FindingCode::BsmrtRecordTruncated,
                           recordLoc(FindingCode::BsmrtRecordTruncated),
                           "bsMRT bCnt is smaller than the 8-byte record header",
                           {numberDetail("b_cnt", b_cnt), numberDetail("offset", pos)});
                break;
            }

            if (static_cast<std::uint64_t>(pos) + b_cnt > kMcellPayloadCap) {
                std::uint64_t end = static_cast<std::uint64_t>(pos) + b_cnt;
                std::ostringstream message;
                message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                        << " s" << mcell.slot << " bsMRT record #" << record_index
                        << " type=" << b_type << " at offset " << pos
                        << " has bCnt=" << b_cnt << " and ends at " << end
                        << " beyond Mcell payload end " << kMcellPayloadCap;
                addFinding(FindingCode::BsmrtRecordOverrun,
                           recordLoc(FindingCode::BsmrtRecordOverrun), message.str(),
                           {textDetail("record_type", std::to_string(b_type)),
                            numberDetail("offset", pos),
                            numberDetail("b_cnt", b_cnt),
                            numberDetail("record_end", end),
                            numberDetail("payload_cap", kMcellPayloadCap)});
                break;
            }

            ParsedRecord parsed;
            parsed.index = record_index;
            parsed.type = b_type;
            parsed.offset = pos;
            parsed.b_cnt = b_cnt;
            parseRecordBody(mcell, parsed, record);
            mcell.records.push_back(std::move(parsed));
            ++recordsDecoded_;

            pos += b_cnt;
            ++record_index;
        }
    }

    void parseRecordBody(const ParsedMcell& mcell, ParsedRecord& record,
                         const std::uint8_t* raw) {
        const std::uint8_t* body = raw + kBsMrtHeaderSize;

        if (record.type == kBsTypeAttr) {
            if (record.b_cnt >= kBsMrtHeaderSize + kAttrPayloadBytes) {
                record.has_attr = true;
                record.bf_id = loadLe64(body + kAttrBfIdOffset);
                const std::uint32_t flags = loadLe32(body + kAttrFlagsOffset);
                record.attr_active = (flags & kAttrFlagActive) != 0;
            } else {
                addFinding(FindingCode::BsmrtRecordTruncated,
                           location(mcell.table, mcell.page,
                                    static_cast<int>(mcell.slot), mcell.mcid,
                                    static_cast<int>(record.index), record.type),
                           "BSR_ATTR record is shorter than its fixed payload",
                           {numberDetail("b_cnt", record.b_cnt)});
            }
            return;
        }

        if (record.type == kBsTypeXtnts || record.type == kBsTypeXtraXtnts ||
            record.type == kBsTypeShadowXtnts) {
            if (record.b_cnt < kBsMrtHeaderSize + kXtEntriesOffset) {
                addFinding(FindingCode::BsmrtRecordTruncated,
                           location(mcell.table, mcell.page,
                                    static_cast<int>(mcell.slot), mcell.mcid,
                                    static_cast<int>(record.index), record.type),
                           "Extent record is shorter than its entry-count header",
                           {numberDetail("b_cnt", record.b_cnt)});
                return;
            }
            const std::uint32_t entry_count = loadLe32(body + kXtEntryCountOffset);
            const std::uint64_t needed =
                static_cast<std::uint64_t>(kXtEntriesOffset) +
                static_cast<std::uint64_t>(entry_count) * kXtEntrySize;
            if (needed > record.b_cnt - kBsMrtHeaderSize) {
                addFinding(FindingCode::BsmrtRecordTruncated,
                           location(mcell.table, mcell.page,
                                    static_cast<int>(mcell.slot), mcell.mcid,
                                    static_cast<int>(record.index), record.type),
                           "Extent entry array overruns the bsMRT record length",
                           {numberDetail("entry_count", entry_count),
                            numberDetail("b_cnt", record.b_cnt)});
                return;
            }

            for (std::uint32_t i = 0; i < entry_count; ++i) {
                const std::uint8_t* entry = body + kXtEntriesOffset +
                                             static_cast<std::size_t>(i) * kXtEntrySize;
                ExtentInfo extent;
                extent.table = static_cast<std::uint32_t>(mcell.table);
                extent.page = mcell.page;
                extent.slot = mcell.slot;
                extent.mcid = mcell.mcid;
                extent.record_index = record.index;
                extent.record_type = record.type;
                extent.logical_page = loadLe64(entry + kXtLogicalPageOffset);
                extent.vd_blk = loadLe64(entry + kXtVdBlkOffset);
                extent.block_len = loadLe32(entry + kXtBlockLenOffset);
                record.extents.push_back(extent);
            }
        }
        // Unknown record types are decoded as opaque records; no semantic rule.
    }

    // -----------------------------------------------------------------------
    // Mcell chain cycle detection (iterative functional-graph walk).
    // -----------------------------------------------------------------------

    void detectChainCycles(TableKind kind, const std::vector<ParsedMcell>& mcells,
                          std::uint32_t table_pages) {
        const std::size_t total = mcells.size();
        std::vector<int> state(total, 0); // 0=unvisited, 1=in path, 2=done

        auto indexOf = [&](std::uint32_t page, std::uint32_t slot) -> std::size_t {
            return static_cast<std::size_t>(page) * kMcellsPerPage + slot;
        };

        auto edgeTarget = [&](const ParsedMcell& mcell) -> long long {
            if (mcell.next_mcid == kMcidEnd) return -1;
            const std::uint32_t page = mcidPage(mcell.next_mcid);
            const std::uint32_t slot = mcidSlot(mcell.next_mcid);
            if (page >= table_pages || slot >= kMcellsPerPage) return -1; // reported
            const ParsedMcell& target = mcells[indexOf(page, slot)];
            if (!target.allocated) return -1; // chain terminates at a free slot
            if (mcell.next_mcid == mcell.mcid) return -1; // self-reference reported
            return static_cast<long long>(indexOf(page, slot));
        };

        for (std::size_t start = 0; start < total; ++start) {
            if (!mcells[start].allocated || state[start] != 0) continue;

            std::vector<std::size_t> path;
            std::size_t cursor = start;
            while (true) {
                if (state[cursor] == 2) break;
                if (state[cursor] == 1) {
                    auto it = std::find(path.begin(), path.end(), cursor);
                    if (it != path.end()) {
                        reportCycle(kind, mcells, path, it - path.begin(), cursor);
                    }
                    break;
                }
                state[cursor] = 1;
                path.push_back(cursor);
                const long long next = edgeTarget(mcells[cursor]);
                if (next < 0) break;
                cursor = static_cast<std::size_t>(next);
            }
            for (std::size_t node : path) state[node] = 2;
        }
    }

    void reportCycle(TableKind kind, const std::vector<ParsedMcell>& mcells,
                     const std::vector<std::size_t>& path, std::size_t cycle_start,
                     std::size_t repeat_index) {
        std::vector<std::size_t> members(path.begin() + static_cast<long>(cycle_start),
                                         path.end());
        members.push_back(repeat_index); // closing edge target

        std::string cycle_text;
        SourceLocation loc = location(kind, mcells[members.front()].page,
                                      static_cast<int>(mcells[members.front()].slot),
                                      mcells[members.front()].mcid);
        std::ostringstream message;
        message << tableKindName(kind) << " Mcell chain contains a closed loop: ";
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (i) message << " -> ";
            const ParsedMcell& member = mcells[members[i]];
            message << "p" << member.page << "s" << member.slot << "("
                    << hexU32(member.mcid) << ")";
            if (i == members.size() - 1) message << " -> (repeat)";
            if (i < members.size() - 1) {
                cycle_text += hexU32(member.mcid);
                cycle_text += ",";
            }
        }
        if (!cycle_text.empty()) cycle_text.pop_back();

        std::vector<FindingDetail> details;
        details.emplace_back();
        details.back().key = "cycle_mcids";
        details.back().text = cycle_text;
        details.emplace_back();
        details.back().key = "cycle_length";
        details.back().is_number = true;
        details.back().number = members.size() - 1; // distinct nodes in the loop
        addFinding(FindingCode::McellChainCycle, loc, message.str(), std::move(details));
    }

    // -----------------------------------------------------------------------
    // SBM parsing + XOR verification
    // -----------------------------------------------------------------------

    void scanSbmTable(const TableView& view) {
        const std::uint32_t pages = decodedPages(view);
        for (std::uint32_t page = 0; page < pages; ++page) {
            const std::uint8_t* page_ptr = view.ptr + static_cast<std::size_t>(page) * kPageSize;
            const std::uint32_t magic = loadLe32(page_ptr + kSbmMagicOffset);
            const std::uint32_t bit_count = loadLe32(page_ptr + kSbmBitCountOffset);
            const std::uint32_t bitmap_bytes = loadLe32(page_ptr + kSbmBitmapBytesOffset);
            const std::uint32_t stored_xor = loadLe32(page_ptr + kSbmXorCheckOffset);
            const std::uint32_t computed_xor = xorBitmapWords(page_ptr + kSbmBitmapOffset);
            const bool ok = (stored_xor == computed_xor);

            SbmModel model;
            model.ordinal = page;
            model.page = page_ptr;
            model.stored_xor = stored_xor;
            model.computed_xor = computed_xor;
            model.xor_ok = ok;
            model.bit_count = bit_count;
            model.bitmap_bytes = bitmap_bytes;
            sbm_models_.push_back(model);

            SbmPageInfo info;
            info.page_index = page;
            info.stored_xor = stored_xor;
            info.computed_xor = computed_xor;
            info.xor_ok = ok;
            info.bit_count = bit_count;
            info.bitmap_bytes = bitmap_bytes;
            sbmPageInfos_.push_back(info);

            if (magic == kSbmMagic && !ok) {
                std::ostringstream message;
                message << "SBM page " << page << " XOR check mismatch: stored="
                        << hexU32(stored_xor) << " computed=" << hexU32(computed_xor);
                addFinding(FindingCode::SbmXorMismatch,
                           location(TableKind::Sbm, page), message.str(),
                           {textDetail("stored_xor", hexU32(stored_xor)),
                            textDetail("computed_xor", hexU32(computed_xor)),
                            numberDetail("page_index", page)});
            } else if (magic != kSbmMagic) {
                // A page that does not carry the SBM magic is not an SBM page in
                // this contract; the container geometry already located the SBM.
            }
        }
    }

    // Scan the SBM bits covering [lo, hi). Returns free-block statistics.
    struct FreeScan {
        bool fully_covered = false;
        bool xor_trusted = true;
        std::uint64_t first_free = 0;
        std::uint64_t free_count = 0;
    };

    FreeScan scanFreeBits(std::uint64_t lo, std::uint64_t hi) const {
        FreeScan scan;
        scan.fully_covered = (lo < hi);
        std::uint64_t cursor = lo;
        while (cursor < hi) {
            const std::uint64_t page_ordinal = cursor / kSbmBitsPerPage;
            if (page_ordinal >= sbm_models_.size()) {
                scan.fully_covered = false;
                break;
            }
            const SbmModel& page = sbm_models_[static_cast<std::size_t>(page_ordinal)];
            if (!page.xor_ok) scan.xor_trusted = false;

            const std::uint64_t page_first_bit = page_ordinal * kSbmBitsPerPage;
            const std::uint64_t page_last_bit = page_first_bit + kSbmBitsPerPage;
            const std::uint64_t segment_end = std::min(hi, page_last_bit);
            std::uint64_t bit_cursor = cursor;

            while (bit_cursor < segment_end) {
                const std::uint64_t bit_in_bitmap = bit_cursor - page_first_bit;
                const std::uint32_t byte_index =
                    static_cast<std::uint32_t>(bit_in_bitmap / 8u);
                const std::uint32_t start_bit =
                    static_cast<std::uint32_t>(bit_in_bitmap % 8u);
                const std::uint64_t byte_first_global = page_first_bit +
                                                        static_cast<std::uint64_t>(byte_index) * 8u;
                const std::uint64_t byte_end_global = byte_first_global + 8u;
                const std::uint64_t window_end = std::min(segment_end, byte_end_global);
                const std::uint32_t end_bit =
                    static_cast<std::uint32_t>(window_end - byte_first_global); // 1..8

                const std::uint32_t low_mask = (start_bit == 0) ? 0u : ((1u << start_bit) - 1u);
                const std::uint32_t high_mask = (end_bit == 8) ? 0xFFu : ((1u << end_bit) - 1u);
                const std::uint32_t mask = high_mask & ~low_mask;
                const std::uint32_t byte_value = page.page[kSbmBitmapOffset + byte_index];
                const std::uint32_t used_in_window = byte_value & mask;
                const std::uint32_t window_bits = end_bit - start_bit;
                const std::uint32_t free_in_window = window_bits - popcount32(used_in_window);

                if (free_in_window > 0) {
                    scan.free_count += free_in_window;
                    if (scan.free_count == static_cast<std::uint64_t>(free_in_window)) {
                        const std::uint32_t free_bits = (~byte_value) & mask;
                        const int first = ctz32(free_bits);
                        scan.first_free = byte_first_global + static_cast<std::uint64_t>(first);
                    }
                }
                bit_cursor = window_end;
            }
            cursor = segment_end;
        }
        return scan;
    }

    // -----------------------------------------------------------------------
    // Extent semantic validation (monotonic logical pages + physical range).
    // -----------------------------------------------------------------------

    void validateExtents() {
        for (const auto* table : {&rbMcells_, &bmMcells_}) {
            for (const ParsedMcell& mcell : *table) {
                for (const ParsedRecord& record : mcell.records) {
                    if (record.extents.empty()) continue;

                    for (std::size_t i = 1; i < record.extents.size(); ++i) {
                        const ExtentInfo& previous = record.extents[i - 1];
                        const ExtentInfo& current = record.extents[i];
                        if (current.logical_page <= previous.logical_page) {
                            std::ostringstream message;
                            message << tableKindName(mcell.table) << " Mcell p"
                                    << mcell.page << " s" << mcell.slot
                                    << " record #" << record.index << " type "
                                    << record.type << ": logical page sequence "
                                    << previous.logical_page << " -> "
                                    << current.logical_page
                                    << " is not strictly increasing";
                            addFinding(FindingCode::BsrLogicalPageNotMonotonic,
                                       location(mcell.table, mcell.page,
                                                static_cast<int>(mcell.slot), mcell.mcid,
                                                static_cast<int>(record.index), record.type),
                                       message.str(),
                                       {numberDetail("previous_logical_page",
                                                     previous.logical_page),
                                        numberDetail("current_logical_page",
                                                     current.logical_page),
                                        numberDetail("entry_index",
                                                     static_cast<std::uint64_t>(i))});
                        }
                    }

                    for (const ExtentInfo& extent : record.extents) {
                        validatePhysicalRange(mcell, record, extent);
                    }
                }
            }
        }
    }

    void validatePhysicalRange(const ParsedMcell& mcell, const ParsedRecord& record,
                               const ExtentInfo& extent) {
        SourceLocation loc = location(mcell.table, mcell.page,
                                      static_cast<int>(mcell.slot), mcell.mcid,
                                      static_cast<int>(record.index), record.type,
                                      extent.vd_blk, true);

        if (extent.block_len > 0 &&
            extent.vd_blk > std::numeric_limits<std::uint64_t>::max() - extent.block_len) {
            std::ostringstream message;
            message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                    << " s" << mcell.slot << " extent logicalPg="
                    << extent.logical_page << " vdBlk=" << hexU64(extent.vd_blk)
                    << " + blockLen=" << extent.block_len
                    << " wraps the 64-bit address space";
            addFinding(FindingCode::ExtentPhysicalWrap, loc, message.str(),
                       {numberDetail("logical_page", extent.logical_page),
                        numberDetail("vd_blk", extent.vd_blk),
                        numberDetail("block_len", extent.block_len)});
            return;
        }

        const std::uint64_t end_block = extent.vd_blk + extent.block_len;
        if (extent.vd_blk >= volume_blocks_ || end_block > volume_blocks_) {
            std::ostringstream message;
            message << tableKindName(mcell.table) << " Mcell p" << mcell.page
                    << " s" << mcell.slot << " extent logicalPg="
                    << extent.logical_page << " physical blocks [" << extent.vd_blk
                    << ", " << end_block << ") exceed volume boundary "
                    << volume_blocks_;
            addFinding(FindingCode::ExtentOutOfVolume, loc, message.str(),
                       {numberDetail("logical_page", extent.logical_page),
                        numberDetail("vd_blk", extent.vd_blk),
                        numberDetail("block_len", extent.block_len),
                        numberDetail("end_block", end_block),
                        numberDetail("volume_blocks", volume_blocks_)});
        }
    }

    // -----------------------------------------------------------------------
    // Ownership resolution + exposed bit-file model.
    // -----------------------------------------------------------------------

    void resolveOwnershipAndBuildModel() {
        std::unordered_map<std::uint64_t, std::uint64_t> owner;
        std::set<std::uint64_t> synthetic_owners;

        auto keyOf = [](const ParsedMcell& m) {
            return mcellKey(m.table, m.page, m.slot);
        };

        // Pass 1: BSR_ATTR in the same Mcell declares the bit-file identity.
        for (const auto* table : {&rbMcells_, &bmMcells_}) {
            for (const ParsedMcell& mcell : *table) {
                for (const ParsedRecord& record : mcell.records) {
                    if (record.type == kBsTypeAttr && record.has_attr) {
                        owner.emplace(keyOf(mcell), record.bf_id);
                    }
                }
            }
        }

        // Pass 2: forward Mcell chains (primary -> XTRA/SHADOW continuations)
        // inherit the chain-head bit-file identity.
        for (auto* table : {&rbMcells_, &bmMcells_}) {
            const std::uint32_t pages = static_cast<std::uint32_t>(table->size() / kMcellsPerPage);
            auto targetIndex = [&](const ParsedMcell& mcell) -> long long {
                if (mcell.next_mcid == kMcidEnd) return -1;
                const std::uint32_t page = mcidPage(mcell.next_mcid);
                const std::uint32_t slot = mcidSlot(mcell.next_mcid);
                if (page >= pages || slot >= kMcellsPerPage) return -1;
                const ParsedMcell& target =
                    (*table)[static_cast<std::size_t>(page) * kMcellsPerPage + slot];
                if (!target.allocated) return -1;
                return static_cast<long long>(
                    static_cast<std::size_t>(page) * kMcellsPerPage + slot);
            };

            for (const ParsedMcell& head : *table) {
                auto head_it = owner.find(keyOf(head));
                if (head_it == owner.end()) continue;
                const std::uint64_t bf_id = head_it->second;
                std::vector<std::size_t> stack;
                std::set<std::size_t> visited;
                const long long first = targetIndex(head);
                if (first >= 0) stack.push_back(static_cast<std::size_t>(first));
                while (!stack.empty()) {
                    const std::size_t index = stack.back();
                    stack.pop_back();
                    if (!visited.insert(index).second) continue;
                    const ParsedMcell& current = (*table)[index];
                    const std::uint64_t key = keyOf(current);
                    if (owner.find(key) == owner.end()) owner.emplace(key, bf_id);
                    const long long next = targetIndex(current);
                    if (next >= 0) stack.push_back(static_cast<std::size_t>(next));
                }
            }
        }

        // Pass 3: extent-bearing Mcells without an attribute get a synthetic
        // per-Mcell owner so their blocks still participate in SBM/alias checks.
        std::uint64_t synthetic_counter = 0;
        for (const auto* table : {&rbMcells_, &bmMcells_}) {
            for (const ParsedMcell& mcell : *table) {
                bool has_extents = false;
                for (const ParsedRecord& record : mcell.records) {
                    if (!record.extents.empty()) { has_extents = true; break; }
                }
                if (!has_extents) continue;
                const std::uint64_t key = keyOf(mcell);
                if (owner.find(key) == owner.end()) {
                    const std::uint64_t pseudo =
                        0x8000000000000000ULL | (++synthetic_counter);
                    owner.emplace(key, pseudo);
                    synthetic_owners.insert(pseudo);
                }
            }
        }

        // Build the exposed bit-file model and the physical range list.
        std::map<std::uint64_t, BitFileInfo> files;
        for (const auto* table : {&rbMcells_, &bmMcells_}) {
            for (const ParsedMcell& mcell : *table) {
                const auto owner_it = owner.find(keyOf(mcell));
                if (owner_it == owner.end()) continue;
                const std::uint64_t bf_id = owner_it->second;
                BitFileInfo& file = files[bf_id];
                if (file.bf_id == 0 && file.label.empty()) {
                    file.bf_id = bf_id;
                    file.synthetic = synthetic_owners.count(bf_id) != 0;
                    if (file.synthetic) {
                        std::ostringstream label;
                        label << "synthetic:" << tableKindName(mcell.table)
                              << ":p" << mcell.page << ":s" << mcell.slot;
                        file.label = label.str();
                        file.primary_mcid = mcell.mcid;
                    } else {
                        char buffer[32];
                        std::snprintf(buffer, sizeof(buffer), "%llu",
                                      static_cast<unsigned long long>(bf_id));
                        file.label = buffer;
                        file.primary_mcid = mcell.mcid;
                    }
                }
                for (const ParsedRecord& record : mcell.records) {
                    if (record.type == kBsTypeAttr && record.has_attr &&
                        record.bf_id == bf_id) {
                        file.active = file.active || record.attr_active;
                    }
                    for (const ExtentInfo& extent : record.extents) {
                        file.extents.push_back(extent);
                        if (isRangeValid(extent)) {
                            OwnedRange range;
                            range.lo = extent.vd_blk;
                            range.hi = extent.vd_blk + extent.block_len;
                            range.bf_id = bf_id;
                            range.extent = extent;
                            ranges_.push_back(std::move(range));
                        }
                    }
                }
            }
        }
        for (auto& entry : files) bitFiles_.push_back(std::move(entry.second));
    }

    bool isRangeValid(const ExtentInfo& extent) const {
        if (extent.block_len > 0 &&
            extent.vd_blk > std::numeric_limits<std::uint64_t>::max() - extent.block_len) {
            return false;
        }
        const std::uint64_t end = extent.vd_blk + extent.block_len;
        return extent.vd_blk < volume_blocks_ && end <= volume_blocks_ &&
               extent.block_len > 0;
    }

    // -----------------------------------------------------------------------
    // Cross-table consistency: SBM free-bit contradiction + block aliasing.
    // -----------------------------------------------------------------------

    void checkSbmConsistency() {
        for (const OwnedRange& range : ranges_) {
            FreeScan scan = scanFreeBits(range.lo, range.hi);
            if (!scan.fully_covered || !scan.xor_trusted || scan.free_count == 0) {
                continue;
            }
            const ExtentInfo& extent = range.extent;
            std::ostringstream message;
            message << "Active bit file bf=" << range.bf_id << " occupies physical blocks ["
                    << range.lo << ", " << range.hi << ") but the SBM marks "
                    << scan.free_count << " block(s) free; first free block="
                    << scan.first_free;
            addFinding(FindingCode::SbmBlockFreeButReferenced,
                       location(static_cast<TableKind>(extent.table), extent.page,
                                 static_cast<int>(extent.slot), extent.mcid,
                                 static_cast<int>(extent.record_index),
                                 extent.record_type, scan.first_free, true),
                       message.str(),
                       {numberDetail("bf_id", range.bf_id),
                        numberDetail("range_start", range.lo),
                        numberDetail("range_end", range.hi),
                        numberDetail("free_block", scan.first_free),
                        numberDetail("free_blocks", scan.free_count)});
        }
    }

    void checkBlockAliases() {
        for (std::size_t i = 0; i < ranges_.size(); ++i) {
            for (std::size_t j = i + 1; j < ranges_.size(); ++j) {
                const OwnedRange& a = ranges_[i];
                const OwnedRange& b = ranges_[j];
                if (a.bf_id == b.bf_id) continue;
                const std::uint64_t overlap_lo = std::max(a.lo, b.lo);
                const std::uint64_t overlap_hi = std::min(a.hi, b.hi);
                if (overlap_lo >= overlap_hi) continue;

                const ExtentInfo& extent = a.extent;
                std::ostringstream message;
                message << "Disk block alias: blocks [" << overlap_lo << ", "
                        << overlap_hi << ") are referenced by two distinct bit files "
                        << "bf=" << a.bf_id << " and bf=" << b.bf_id;
                addFinding(FindingCode::BlockAlias,
                           location(static_cast<TableKind>(extent.table), extent.page,
                                    static_cast<int>(extent.slot), extent.mcid,
                                    static_cast<int>(extent.record_index),
                                    extent.record_type, overlap_lo, true),
                           message.str(),
                           {numberDetail("owner_a", a.bf_id),
                            numberDetail("owner_b", b.bf_id),
                            textDetail("owners",
                                       std::to_string(a.bf_id) + "," + std::to_string(b.bf_id)),
                            numberDetail("alias_start", overlap_lo),
                            numberDetail("alias_end", overlap_hi),
                            numberDetail("alias_blocks", overlap_hi - overlap_lo)});
            }
        }
    }

    void sortFindings() {
        auto rank = [](TableKind kind) {
            switch (kind) {
                case TableKind::Volume: return 0;
                case TableKind::Rbmt:   return 1;
                case TableKind::Bmt:    return 2;
                case TableKind::Sbm:    return 3;
            }
            return 4;
        };
        std::stable_sort(result_.findings.begin(), result_.findings.end(),
                         [&](const Finding& a, const Finding& b) {
                             const SourceLocation& la = a.location;
                             const SourceLocation& lb = b.location;
                             if (rank(la.table) != rank(lb.table))
                                 return rank(la.table) < rank(lb.table);
                             if (la.page != lb.page) return la.page < lb.page;
                             if (la.slot != lb.slot) return la.slot < lb.slot;
                             if (la.record_index != lb.record_index)
                                 return la.record_index < lb.record_index;
                             return std::strcmp(a.code_name.c_str(), b.code_name.c_str()) < 0;
                         });
    }

    static FindingDetail numberDetail(const std::string& key, std::uint64_t value) {
        FindingDetail detail;
        detail.key = key;
        detail.is_number = true;
        detail.number = value;
        return detail;
    }

    static FindingDetail textDetail(const std::string& key, const std::string& value) {
        FindingDetail detail;
        detail.key = key;
        detail.is_number = false;
        detail.text = value;
        return detail;
    }

    const TableView& rbmt_;
    const TableView& bmt_;
    const TableView& sbm_;
    std::uint64_t volume_blocks_;
    std::uint32_t block_size_;
    const ScanOptions& options_;
    ScanResult& result_;

    std::vector<ParsedMcell> rbMcells_;
    std::vector<ParsedMcell> bmMcells_;
    std::vector<SbmModel> sbm_models_;
    std::vector<SbmPageInfo> sbmPageInfos_;
    std::vector<BitFileInfo> bitFiles_;
    std::vector<OwnedRange> ranges_;
    std::uint32_t recordsDecoded_ = 0;
};

} // namespace

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------

ScanResult scanTables(const std::vector<std::uint8_t>& rbmt_pages,
                      const std::vector<std::uint8_t>& bmt_pages,
                      const std::vector<std::uint8_t>& sbm_pages,
                      std::uint64_t volume_blocks,
                      std::uint32_t block_size,
                      const ScanOptions& options) {
    ScanResult result;
    result.stats.image_bytes = rbmt_pages.size() + bmt_pages.size() + sbm_pages.size();

    TableView rbmt{rbmt_pages.data(), rbmt_pages.size(),
                   static_cast<std::uint32_t>(rbmt_pages.size() / kPageSize)};
    TableView bmt{bmt_pages.data(), bmt_pages.size(),
                  static_cast<std::uint32_t>(bmt_pages.size() / kPageSize)};
    TableView sbm{sbm_pages.data(), sbm_pages.size(),
                  static_cast<std::uint32_t>(sbm_pages.size() / kPageSize)};

    Engine engine(rbmt, bmt, sbm, volume_blocks, block_size, options, result);
    engine.run();
    return result;
}

ScanResult scanView(const std::uint8_t* data, std::size_t size,
                    const ScanOptions& options) {
    ScanResult result;
    result.stats.image_bytes = size;

    if (data == nullptr || size < kVolumeHeaderBytes) {
        result.ok = false;
        result.error = "image is smaller than the 128-byte volume header";
        Finding finding;
        finding.code = FindingCode::ImageTooShort;
        finding.severity = Severity::Critical;
        finding.code_name = findingCodeName(finding.code);
        finding.message = "Raw byte stream is too short to contain the AdvFS volume header";
        finding.location.table = TableKind::Volume;
        finding.addNumber("image_bytes", size);
        finding.addNumber("header_bytes", kVolumeHeaderBytes);
        result.findings.push_back(std::move(finding));
        return result;
    }

    if (std::memcmp(data + kVolMagicOffset, kVolumeMagic, sizeof(kVolumeMagic)) != 0) {
        result.ok = false;
        result.error = "volume magic mismatch";
        Finding finding;
        finding.code = FindingCode::BadMagic;
        finding.severity = Severity::Critical;
        finding.code_name = findingCodeName(finding.code);
        finding.message = "Volume header magic is not 'ADVFSGS1'";
        finding.location.table = TableKind::Volume;
        result.findings.push_back(std::move(finding));
        return result;
    }

    const std::uint32_t page_size = loadLe32(data + kVolPageSizeOffset);
    const std::uint32_t block_size = loadLe32(data + kVolBlockSizeOffset);
    const std::uint64_t volume_blocks = loadLe64(data + kVolVolumeBlocksOffset);
    const std::uint32_t rbmt_pages = loadLe32(data + kVolRbmtPagesOffset);
    const std::uint32_t bmt_pages = loadLe32(data + kVolBmtPagesOffset);
    const std::uint32_t sbm_pages = loadLe32(data + kVolSbmPagesOffset);
    const std::uint32_t rbmt_start = loadLe32(data + kVolRbmtStartOffset);
    const std::uint32_t bmt_start = loadLe32(data + kVolBmtStartOffset);
    const std::uint32_t sbm_start = loadLe32(data + kVolSbmStartOffset);

    result.stats.page_size = page_size;
    result.stats.block_size = block_size;
    result.stats.volume_blocks = volume_blocks;
    result.stats.rbmt_pages = rbmt_pages;
    result.stats.bmt_pages = bmt_pages;
    result.stats.sbm_pages = sbm_pages;

    if (page_size != kPageSize) {
        result.ok = false;
        result.error = "unsupported page size";
        Finding finding;
        finding.code = FindingCode::BadPageSize;
        finding.severity = Severity::Critical;
        finding.code_name = findingCodeName(finding.code);
        finding.message = "Only 8192-byte pages are supported";
        finding.location.table = TableKind::Volume;
        finding.addNumber("page_size", page_size);
        finding.addNumber("expected", kPageSize);
        result.findings.push_back(std::move(finding));
        return result;
    }

    const std::size_t image_pages = size / kPageSize;

    auto makeView = [&](TableKind kind, std::uint32_t start,
                        std::uint32_t count) -> TableView {
        TableView view;
        view.page_limit = count;
        if (start >= image_pages) {
            addContainerTruncation(result, kind, start, count, 0);
            return view;
        }
        const std::size_t offset = static_cast<std::size_t>(start) * kPageSize;
        view.ptr = data + offset;
        view.bytes = size - offset;
        const std::uint32_t present = static_cast<std::uint32_t>(view.bytes / kPageSize);
        if (present < count) {
            addContainerTruncation(result, kind, start, count, present);
        }
        return view;
    };

    TableView rbmt_view = makeView(TableKind::Rbmt, rbmt_start, rbmt_pages);
    TableView bmt_view = makeView(TableKind::Bmt, bmt_start, bmt_pages);
    TableView sbm_view = makeView(TableKind::Sbm, sbm_start, sbm_pages);

    Engine engine(rbmt_view, bmt_view, sbm_view, volume_blocks, block_size, options, result);
    engine.run();
    return result;
}

ScanResult scanBytes(const std::vector<std::uint8_t>& image, const ScanOptions& options) {
    return scanView(image.data(), image.size(), options);
}

ScanResult scanFile(const std::string& path, const ScanOptions& options) {
    ScanResult result;
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        result.ok = false;
        result.error = "cannot open image: " + path;
        Finding finding;
        finding.code = FindingCode::ReadFailed;
        finding.severity = Severity::Critical;
        finding.code_name = findingCodeName(finding.code);
        finding.message = "Failed to open image file: " + path;
        finding.location.table = TableKind::Volume;
        finding.addText("path", path);
        result.findings.push_back(std::move(finding));
        return result;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff length = file.tellg();
    file.seekg(0, std::ios::beg);
    if (length < 0) {
        result.ok = false;
        result.error = "cannot determine image size: " + path;
        return result;
    }

    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(length));
    if (length > 0) {
        file.read(reinterpret_cast<char*>(buffer.data()), length);
        if (!file) {
            result.ok = false;
            result.error = "short read from image: " + path;
            return result;
        }
    }
    return scanBytes(buffer, options);
}

} // namespace advfs
