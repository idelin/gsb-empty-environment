// emf_audit implementation - see include/emf_audit/emf_audit.hpp.
// Pure C++17, standard library only.

#include "emf_audit/emf_audit.hpp"

#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace emf_audit {

namespace {

// ---------------------------------------------------------------------------
// Little-endian readers (caller guarantees the 4/2 bytes are in bounds for
// the hot record paths; the safe rd* helpers are used for header fields).
// ---------------------------------------------------------------------------

std::uint16_t u16le(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t u32le(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

bool rd16(const std::uint8_t* d, std::size_t n, std::size_t off, std::uint16_t& out) {
    if (off > n || n - off < 2) return false;
    out = u16le(d + off);
    return true;
}

bool rd32(const std::uint8_t* d, std::size_t n, std::size_t off, std::uint32_t& out) {
    if (off > n || n - off < 4) return false;
    out = u32le(d + off);
    return true;
}

bool mulOverflowU64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) return true;
    out = a * b;
    return false;
}

bool addOverflowU64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
    if (b > std::numeric_limits<std::uint64_t>::max() - a) return true;
    out = a + b;
    return false;
}

std::string num(std::uint64_t v) { return std::to_string(v); }

std::string snum(std::int64_t v) { return std::to_string(v); }

std::string hex32(std::uint32_t v) {
    std::ostringstream os;
    os << "0x" << std::hex << std::setw(8) << std::setfill('0') << v
       << std::dec << std::setfill(' ');
    return os.str();
}

const char* recordTypeName(std::uint32_t type) {
    switch (type) {
        case emr::HEADER: return "EMR_HEADER";
        case emr::POLYPOLYGON: return "EMR_POLYPOLYGON";
        case emr::EOF_RECORD: return "EMR_EOF";
        case emr::SELECTOBJECT: return "EMR_SELECTOBJECT";
        case emr::CREATEPEN: return "EMR_CREATEPEN";
        case emr::CREATEBRUSHINDIRECT: return "EMR_CREATEBRUSHINDIRECT";
        case emr::DELETEOBJECT: return "EMR_DELETEOBJECT";
        case emr::CREATEPALETTE: return "EMR_CREATEPALETTE";
        case emr::BITBLT: return "EMR_BITBLT";
        case emr::SETDIBITSTODEVICE: return "EMR_SETDIBITSTODEVICE";
        case emr::STRETCHDIBITS: return "EMR_STRETCHDIBITS";
        case emr::POLYPOLYGON16: return "EMR_POLYPOLYGON16";
        case emr::EXTCREATEFONTINDIRECTW: return "EMR_EXTCREATEFONTINDIRECTW";
        case emr::CREATEMONOBRUSH: return "EMR_CREATEMONOBRUSH";
        case emr::CREATEDIBPATTERNBRUSHPT: return "EMR_CREATEDIBPATTERNBRUSHPT";
        case emr::EXTCREATEPEN: return "EMR_EXTCREATEPEN";
        case 0x00000002u: return "EMR_POLYBEZIER";
        case 0x00000003u: return "EMR_POLYGON";
        case 0x00000004u: return "EMR_POLYLINE";
        case 0x00000007u: return "EMR_POLYPOLYLINE";
        case 0x00000009u: return "EMR_SETWINDOWEXTEX";
        case 0x0000000Au: return "EMR_SETWINDOWORGEX";
        case 0x0000000Bu: return "EMR_SETVIEWPORTEXTEX";
        case 0x0000000Cu: return "EMR_SETVIEWPORTORGEX";
        case 0x0000000Du: return "EMR_SETBRUSHORGEX";
        case 0x0000000Fu: return "EMR_SETPIXELV";
        case 0x00000010u: return "EMR_SETMAPPERFLAGS";
        case 0x00000011u: return "EMR_SETMAPMODE";
        case 0x00000012u: return "EMR_SETBKMODE";
        case 0x00000013u: return "EMR_SETPOLYFILLMODE";
        case 0x00000014u: return "EMR_SETROP2";
        case 0x00000015u: return "EMR_SETSTRETCHBLTMODE";
        case 0x00000016u: return "EMR_SETTEXTALIGN";
        case 0x00000017u: return "EMR_SETCOLORADJUSTMENT";
        case 0x00000018u: return "EMR_SETTEXTCOLOR";
        case 0x00000019u: return "EMR_SETBKCOLOR";
        case 0x0000001Au: return "EMR_OFFSETCLIPRGN";
        case 0x0000001Bu: return "EMR_MOVETOEX";
        case 0x0000001Du: return "EMR_EXCLUDECLIPRECT";
        case 0x0000001Eu: return "EMR_INTERSECTCLIPRECT";
        case 0x00000021u: return "EMR_SAVEDC";
        case 0x00000022u: return "EMR_RESTOREDC";
        case 0x00000023u: return "EMR_SETWORLDTRANSFORM";
        case 0x00000024u: return "EMR_MODIFYWORLDTRANSFORM";
        case 0x00000030u: return "EMR_SELECTPALETTE";
        case 0x00000032u: return "EMR_SETPALETTEENTRIES";
        case 0x00000033u: return "EMR_RESIZEPALETTE";
        case 0x00000034u: return "EMR_REALIZEPALETTE";
        case 0x00000036u: return "EMR_LINETO";
        case 0x0000003Cu: return "EMR_BEGINPATH";
        case 0x0000003Du: return "EMR_ENDPATH";
        case 0x00000046u: return "EMR_COMMENT";
        case 0x00000047u: return "EMR_FILLRGN";
        case 0x0000004Du: return "EMR_STRETCHBLT";
        case 0x0000004Eu: return "EMR_MASKBLT";
        case 0x0000004Fu: return "EMR_PLGBLT";
        case 0x00000053u: return "EMR_EXTTEXTOUTA";
        case 0x00000054u: return "EMR_EXTTEXTOUTW";
        case 0x00000055u: return "EMR_POLYBEZIER16";
        case 0x00000056u: return "EMR_POLYGON16";
        case 0x00000057u: return "EMR_POLYLINE16";
        case 0x00000058u: return "EMR_POLYBEZIERTO16";
        case 0x00000059u: return "EMR_POLYLINETO16";
        case 0x0000005Au: return "EMR_POLYPOLYLINE16";
        default: return "EMR_UNKNOWN";
    }
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    std::ostringstream os;
                    os << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                       << static_cast<int>(static_cast<unsigned char>(c));
                    out += os.str();
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// GDI handle table. Slot 0 is reserved; valid non-stock indices are
// 1..nHandles-1.
// ---------------------------------------------------------------------------

enum class SlotState : std::uint8_t { Empty = 0, Active = 1, Deleted = 2 };

struct HandleSlot {
    SlotState state = SlotState::Empty;
    std::uint32_t created_record = 0; // ordinal of the creating record
};

class HandleTable {
public:
    explicit HandleTable(std::uint16_t n_handles) : n_handles_(n_handles), slots_(n_handles) {}

    std::uint32_t capacity() const { return n_handles_; }

    // The task contract: ihObject == 0 or ihObject >= nHandles is out of
    // range. Stock objects (high bit) are filtered by the caller.
    bool inRange(std::uint32_t ih) const {
        return ih != 0 && ih < static_cast<std::uint32_t>(n_handles_);
    }

    HandleSlot& slot(std::uint32_t ih) { return slots_[ih]; }
    const HandleSlot& slot(std::uint32_t ih) const { return slots_[ih]; }

private:
    std::uint32_t n_handles_;
    std::vector<HandleSlot> slots_;
};

// ---------------------------------------------------------------------------
// Per-record context
// ---------------------------------------------------------------------------

struct RecCtx {
    std::size_t offset;
    std::uint32_t type;
    std::uint32_t index; // zero-based record ordinal (header == 0)
    std::uint32_t size;  // declared iSize
};

struct DibLayout {
    std::uint32_t type;
    std::uint32_t min_size;
    std::uint32_t off_bmi_field;  // offset of offBmiSrc value within record
    std::uint32_t cb_bmi_field;    // offset of cbBmiSrc value
    std::uint32_t off_bits_field;  // offset of offBitsSrc value
    std::uint32_t cb_bits_field;   // offset of cbBitsSrc value
};

const DibLayout DIB_LAYOUTS[] = {
    // EMRSTRETCHDIBITS fixed prefix is 80 bytes; locators at 60/64/68/72.
    {emr::STRETCHDIBITS, 80, 60, 64, 68, 72},
    // EMRSETDIBITSTODEVICE fixed prefix is 68 bytes; locators at 48/52/56/60.
    {emr::SETDIBITSTODEVICE, 68, 48, 52, 56, 60},
    // EMRBITBLT fixed prefix is 100 bytes; locators at 84/88/92/96.
    {emr::BITBLT, 100, 84, 88, 92, 96},
};

const DibLayout* findDibLayout(std::uint32_t type) {
    for (const DibLayout& layout : DIB_LAYOUTS) {
        if (layout.type == type) return &layout;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Auditor
// ---------------------------------------------------------------------------

class Auditor {
public:
    Auditor(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

    Report run() {
        Report report;
        report.stats.input_size = size_;

        if (size_ == 0) {
            addInput(report, FindingCode::InputEmpty, Severity::Error,
                     "empty EMF input: no bytes available to parse");
            return report;
        }
        if (size_ < 8) {
            addInput(report, FindingCode::InputTooShort, Severity::Error,
                     "input is " + num(size_) + " bytes; an EMR record needs at least 8 bytes for Type and Size");
            return report;
        }

        const std::uint32_t first_type = u32le(data_ + 0);
        const std::uint32_t first_size = u32le(data_ + 4);

        if (first_type != emr::HEADER) {
            addFinding(report, FindingCode::FirstRecordNotHeader, Severity::Error, 0, first_type, 0,
                       first_type, emr::HEADER,
                       "first record Type is " + hex32(first_type) + " (" + recordTypeName(first_type) +
                       "); expected EMR_HEADER " + hex32(emr::HEADER));
            return report;
        }

        std::uint32_t signature = 0;
        std::uint32_t version = 0;
        std::uint32_t n_bytes = 0;
        std::uint32_t n_records = 0;
        std::uint16_t n_handles = 0;
        rd32(data_, size_, 40, signature);
        rd32(data_, size_, 44, version);
        rd32(data_, size_, 48, n_bytes);
        rd32(data_, size_, 52, n_records);
        rd16(data_, size_, 56, n_handles);

        report.stats.header_size = first_size;
        report.stats.header_bytes = n_bytes;
        report.stats.header_records = n_records;
        report.stats.header_handles = n_handles;

        const std::uint64_t n_bytes64 = n_bytes;

        if (first_size < HEADER_MIN_SIZE) {
            addFinding(report, FindingCode::HeaderSizeTooSmall, Severity::Error, 0, emr::HEADER, 0,
                       first_size, HEADER_MIN_SIZE,
                       "EMR_HEADER iSize=" + num(first_size) + " is smaller than the fixed header minimum " +
                       num(HEADER_MIN_SIZE) + " bytes");
        }
        if (first_size % 4 != 0) {
            addFinding(report, FindingCode::RecordSizeNotAligned, Severity::Error, 0, emr::HEADER, 0,
                       first_size, 4,
                       "EMR_HEADER iSize=" + num(first_size) + " is not 4-byte aligned");
        }
        if (signature != SIGNATURE_EMF) {
            addFinding(report, FindingCode::BadSignature, Severity::Error, 0, emr::HEADER, 0,
                       signature, SIGNATURE_EMF,
                       "EMR_HEADER dSignature=" + hex32(signature) + " does not match " +
                       hex32(SIGNATURE_EMF) + " (\" EMF\")");
        }
        if (version != VERSION_EMF) {
            addFinding(report, FindingCode::BadVersion, Severity::Error, 0, emr::HEADER, 0,
                       version, VERSION_EMF,
                       "EMR_HEADER nVersion=" + hex32(version) + " does not match required " +
                       hex32(VERSION_EMF));
        }
        if (n_bytes64 > size_) {
            addFinding(report, FindingCode::HeaderBytesExceedsInput, Severity::Error, 0, emr::HEADER, 0,
                       n_bytes, size_,
                       "EMR_HEADER nBytes=" + num(n_bytes) + " exceeds available input size " + num(size_));
        }
        if (static_cast<std::uint64_t>(first_size) > n_bytes64) {
            addFinding(report, FindingCode::RecordExceedsNBytes, Severity::Error, 0, emr::HEADER, 0,
                       first_size, n_bytes,
                       "EMR_HEADER extends to " + num(first_size) + " but nBytes=" + num(n_bytes));
        }
        if (static_cast<std::uint64_t>(first_size) > size_) {
            addFinding(report, FindingCode::TruncatedRecord, Severity::Error, 0, emr::HEADER, 0,
                       first_size, size_,
                       "EMR_HEADER iSize=" + num(first_size) + " exceeds input size " + num(size_));
        }
        if (n_handles == 0) {
            addFinding(report, FindingCode::HeaderNHandlesZero, Severity::Warning, 0, emr::HEADER, 0,
                       0, 0,
                       "EMR_HEADER nHandles is zero: the restricted object table has no usable slots "
                       "(index 0 is reserved); any high-index ihObject reference is out of range");
        }

        if (first_size < 8) {
            addFinding(report, FindingCode::RecordSizeTooSmall, Severity::Error, 0, emr::HEADER, 0,
                       first_size, 8,
                       "EMR_HEADER iSize=" + num(first_size) + " is below the 8-byte EMR prefix; "
                       "cannot continue a linear walk");
            return report;
        }

        HandleTable handles(n_handles);

        std::size_t pos = first_size;
        std::uint32_t ordinal = 1; // EMR_HEADER is ordinal 0
        std::size_t visited = 1;    // EMR_HEADER already counted
        bool reached_eof = false;
        bool prefix_truncated = false;
        std::size_t eof_offset = 0;
        std::uint32_t eof_index = 0;

        while (!reached_eof) {
            if (pos > size_ || size_ - pos < 8) {
                prefix_truncated = true;
                break;
            }

            const std::uint32_t type = u32le(data_ + pos);
            const std::uint32_t rsize = u32le(data_ + pos + 4);
            const std::uint64_t end64 = static_cast<std::uint64_t>(pos) + rsize;
            const RecCtx ctx{pos, type, ordinal, rsize};

            bool fatal = false;
            if (rsize < 8) {
                addRec(report, FindingCode::RecordSizeTooSmall, Severity::Error, ctx, rsize, 8,
                       "record iSize=" + num(rsize) + " is smaller than the 8-byte EMR prefix; a naive "
                       "walker could spin or read out of bounds");
                fatal = true;
            }
            if (rsize % 4 != 0) {
                addRec(report, FindingCode::RecordSizeNotAligned, Severity::Error, ctx, rsize, 4,
                       "record iSize=" + num(rsize) + " is not 4-byte aligned");
            }
            if (end64 > n_bytes64) {
                addRec(report, FindingCode::RecordExceedsNBytes, Severity::Error, ctx, end64, n_bytes64,
                       "record [offset=" + num(pos) + ", iSize=" + num(rsize) + ") ends at " +
                       num(end64) + " beyond EMR_HEADER.nBytes=" + num(n_bytes));
                fatal = true;
            }
            if (end64 > size_) {
                addRec(report, FindingCode::TruncatedRecord, Severity::Error, ctx, end64, size_,
                       "record [offset=" + num(pos) + ", iSize=" + num(rsize) + ") ends at " +
                       num(end64) + " beyond available input size " + num(size_));
                fatal = true;
            }

            if (fatal) break;

            dispatch(report, handles, ctx);
            ++visited;

            if (type == emr::EOF_RECORD) {
                reached_eof = true;
                eof_offset = pos;
                eof_index = ordinal;
                auditEof(report, ctx);
            }

            pos = static_cast<std::size_t>(end64);
            ++ordinal;
        }

        report.stats.records_visited = visited;
        report.stats.reached_eof = reached_eof;
        report.stats.consumed_bytes = static_cast<std::uint64_t>(pos);
        report.stats.objects_created = objects_created_;
        report.stats.select_object_calls = selects_;
        report.stats.stock_object_selects = stock_selects_;
        report.stats.delete_object_calls = deletes_;
        report.stats.dib_records_audited = dib_audited_;
        report.stats.polygon_records_audited = polygon_audited_;

        if (!reached_eof) {
            addFinding(report, FindingCode::UnterminatedStream, Severity::Error, pos, 0, ordinal,
                       0, 0,
                       prefix_truncated
                           ? "stream ended while reading a record header (fewer than 8 bytes remain) "
                             "before EMR_EOF (0x0000000E)"
                           : "traversed records until end of stream without reaching EMR_EOF "
                             "(0x0000000E): unterminated EMF");
        } else {
            if (static_cast<std::uint64_t>(pos) != n_bytes64) {
                addFinding(report, FindingCode::ConsumedBytesMismatch, Severity::Warning, eof_offset,
                           emr::EOF_RECORD, eof_index, pos, n_bytes,
                           "bytes consumed up to EMR_EOF (" + num(pos) + ") differ from "
                           "EMR_HEADER.nBytes=" + num(n_bytes));
            }
            if (pos < size_) {
                addFinding(report, FindingCode::TrailingInputBytes, Severity::Info, pos, 0, eof_index,
                           size_ - pos, 0,
                           num(size_ - pos) + " trailing input byte(s) follow the EMR_EOF record");
            }
        }

        if (visited != n_records) {
            addFinding(report, FindingCode::RecordCountMismatch, Severity::Error, 0, emr::HEADER, 0,
                       visited, n_records,
                       "record walk counted " + num(visited) + " records (including EMR_HEADER and "
                       "EMR_EOF) but EMR_HEADER.nRecords=" + num(n_records));
        }

        return report;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;

    std::size_t objects_created_ = 0;
    std::size_t selects_ = 0;
    std::size_t stock_selects_ = 0;
    std::size_t deletes_ = 0;
    std::size_t dib_audited_ = 0;
    std::size_t polygon_audited_ = 0;

    static void addInput(Report& report, FindingCode code, Severity sev, std::string message) {
        addFinding(report, code, sev, 0, 0, 0, 0, 0, std::move(message));
    }

    static void addFinding(Report& report, FindingCode code, Severity sev,
                           std::uint64_t offset, std::uint32_t type, std::uint32_t index,
                           std::uint64_t value_a, std::uint64_t value_b, std::string message) {
        Finding finding;
        finding.code = code;
        finding.severity = sev;
        finding.record_offset = offset;
        finding.record_type = type;
        finding.record_index = index;
        finding.value_a = value_a;
        finding.value_b = value_b;
        finding.message = std::move(message);
        report.findings.push_back(std::move(finding));
    }

    void addRec(Report& report, FindingCode code, Severity sev, const RecCtx& ctx,
                std::uint64_t value_a, std::uint64_t value_b, std::string message) {
        addFinding(report, code, sev, ctx.offset, ctx.type, ctx.index, value_a, value_b,
                   std::move(message));
    }

    void dispatch(Report& report, HandleTable& handles, const RecCtx& ctx) {
        switch (ctx.type) {
            case emr::SELECTOBJECT:
                auditSelect(report, handles, ctx);
                break;
            case emr::DELETEOBJECT:
                auditDelete(report, handles, ctx);
                break;
            case emr::CREATEPEN:
            case emr::CREATEBRUSHINDIRECT:
            case emr::CREATEPALETTE:
            case emr::EXTCREATEFONTINDIRECTW:
            case emr::CREATEMONOBRUSH:
            case emr::CREATEDIBPATTERNBRUSHPT:
            case emr::EXTCREATEPEN:
                auditCreate(report, handles, ctx);
                break;
            case emr::STRETCHDIBITS:
            case emr::SETDIBITSTODEVICE:
            case emr::BITBLT:
                auditDib(report, ctx);
                break;
            case emr::POLYPOLYGON:
                auditPolygon(report, ctx, POINTL_SIZE);
                break;
            case emr::POLYPOLYGON16:
                auditPolygon(report, ctx, POINTS_SIZE);
                break;
            default:
                break;
        }
    }

    // -- Handle table -------------------------------------------------------

    bool readIhObject(const RecCtx& ctx, std::uint32_t& ih) {
        if (ctx.size < 12) return false; // EMR prefix (8) + ihObject (4)
        ih = u32le(data_ + ctx.offset + 8);
        return true;
    }

    bool checkRange(Report& report, const RecCtx& ctx, std::uint32_t ih,
                    const char* operation, HandleTable& handles) {
        if (handles.inRange(ih)) return true;
        addRec(report, FindingCode::HandleIndexOutOfRange, Severity::Error, ctx, ih,
               handles.capacity(),
               std::string(operation) + " uses ihObject=" + hex32(ih) + " (" + num(ih) +
                   "); valid non-reserved slots satisfy 1 <= ih < nHandles=" +
                   num(handles.capacity()) + " (index 0 is reserved for the metafile)");
        return false;
    }

    void auditCreate(Report& report, HandleTable& handles, const RecCtx& ctx) {
        std::uint32_t ih = 0;
        if (!readIhObject(ctx, ih)) {
            addRec(report, FindingCode::RecordPayloadTooShort, Severity::Error, ctx, ctx.size, 12,
                   "object-creation record iSize=" + num(ctx.size) +
                   " is too short to contain the ihObject handle index at offset 8");
            return;
        }
        ++objects_created_;
        if (!checkRange(report, ctx, ih, "object creation", handles)) return;

        HandleSlot& slot = handles.slot(ih);
        if (slot.state == SlotState::Active) {
            addRec(report, FindingCode::HandleSlotOverwrite, Severity::Error, ctx, ih,
                   slot.created_record,
                   "creation record reassigns live handle slot ih=" + num(ih) +
                       " that already holds an object created at record ordinal " +
                       num(slot.created_record) +
                       " (" + recordTypeName(ctx.type) + "); the previous object was never "
                       "EMR_DELETEOBJECT'd, so the slot is overwritten while still referenced");
        }
        slot.state = SlotState::Active;
        slot.created_record = ctx.index;
    }

    void auditSelect(Report& report, HandleTable& handles, const RecCtx& ctx) {
        std::uint32_t ih = 0;
        if (!readIhObject(ctx, ih)) {
            addRec(report, FindingCode::RecordPayloadTooShort, Severity::Error, ctx, ctx.size, 12,
                   "EMR_SELECTOBJECT iSize=" + num(ctx.size) +
                   " is too short to contain ihObject at offset 8");
            return;
        }
        ++selects_;

        // Stock objects are encoded with the high bit set and are not slots
        // in the nHandles table.
        if ((ih & STOCK_OBJECT_FLAG) != 0) {
            ++stock_selects_;
            return;
        }

        if (!checkRange(report, ctx, ih, "EMR_SELECTOBJECT", handles)) return;

        const HandleSlot& slot = handles.slot(ih);
        if (slot.state == SlotState::Deleted) {
            addRec(report, FindingCode::HandleUseAfterFree, Severity::Critical, ctx, ih,
                   slot.created_record,
                   "EMR_SELECTOBJECT selects freed handle ih=" + num(ih) +
                       "; the slot was created at record ordinal " + num(slot.created_record) +
                       " and later released by EMR_DELETEOBJECT, so this is a post-free reuse "
                       "(dangling GDI handle / UAF)");
        } else if (slot.state == SlotState::Empty) {
            addRec(report, FindingCode::HandleSelectUncreated, Severity::Warning, ctx, ih, 0,
                   "EMR_SELECTOBJECT references table slot ih=" + num(ih) +
                       " that has no preceding object-creation record");
        }
    }

    void auditDelete(Report& report, HandleTable& handles, const RecCtx& ctx) {
        std::uint32_t ih = 0;
        if (!readIhObject(ctx, ih)) {
            addRec(report, FindingCode::RecordPayloadTooShort, Severity::Error, ctx, ctx.size, 12,
                   "EMR_DELETEOBJECT iSize=" + num(ctx.size) +
                   " is too short to contain ihObject at offset 8");
            return;
        }
        ++deletes_;
        if (!checkRange(report, ctx, ih, "EMR_DELETEOBJECT", handles)) return;

        HandleSlot& slot = handles.slot(ih);
        if (slot.state == SlotState::Empty) {
            addRec(report, FindingCode::HandleDeleteUncreated, Severity::Warning, ctx, ih, 0,
                   "EMR_DELETEOBJECT deletes slot ih=" + num(ih) +
                       " which was never created by an object-creation record");
        } else if (slot.state == SlotState::Deleted) {
            addRec(report, FindingCode::HandleDoubleDelete, Severity::Warning, ctx, ih,
                   slot.created_record,
                   "EMR_DELETEOBJECT deletes ih=" + num(ih) +
                       " which was already deleted (double free)");
        } else {
            slot.state = SlotState::Deleted;
        }
    }

    void auditEof(Report& report, const RecCtx& ctx) {
        if (ctx.size < 12) {
            addRec(report, FindingCode::EofSizeLastMismatch, Severity::Error, ctx, ctx.size, 12,
                   "EMR_EOF iSize=" + num(ctx.size) +
                   " is too small to contain the trailing SizeLast field (minimum 12)");
            return;
        }
        // Per [MS-EMF] EMR_EOF, SizeLast is the last field of the record and
        // MUST equal the record Size (iSize). For the canonical 12-byte EOF
        // this is the DWORD at offset 8.
        const std::uint32_t size_last = u32le(data_ + ctx.offset + ctx.size - 4);
        if (size_last != ctx.size) {
            addRec(report, FindingCode::EofSizeLastMismatch, Severity::Error, ctx, size_last,
                   ctx.size,
                   "EMR_EOF trailing nSizeLast=" + hex32(size_last) + " (" + num(size_last) +
                       ") must equal the EMR_EOF record iSize=" + num(ctx.size) + " (" +
                       hex32(ctx.size) + ")");
        }
    }

    // -- DIB audit ----------------------------------------------------------

    void auditDib(Report& report, const RecCtx& ctx) {
        const DibLayout* layout = findDibLayout(ctx.type);
        if (layout == nullptr) return;
        ++dib_audited_;

        const std::uint8_t* rec = data_ + ctx.offset;
        if (ctx.size < layout->min_size) {
            addRec(report, FindingCode::RecordPayloadTooShort, Severity::Error, ctx, ctx.size,
                   layout->min_size,
                   std::string(recordTypeName(ctx.type)) +
                       " fixed prefix is " + num(layout->min_size) +
                       " bytes but iSize=" + num(ctx.size) + "; DIB locators are truncated");
            return;
        }

        const std::uint32_t off_bmi = u32le(rec + layout->off_bmi_field);
        const std::uint32_t cb_bmi = u32le(rec + layout->cb_bmi_field);
        const std::uint32_t off_bits = u32le(rec + layout->off_bits_field);
        const std::uint32_t cb_bits = u32le(rec + layout->cb_bits_field);

        auto range_inside = [&](std::uint32_t off, std::uint32_t cb, const char* label) -> bool {
            const std::uint64_t end = static_cast<std::uint64_t>(off) + cb;
            if (end <= ctx.size) return true;
            addRec(report, FindingCode::DibRangeOutOfRecord, Severity::Error, ctx, end, ctx.size,
                   std::string(recordTypeName(ctx.type)) + " " + label + " range [off=" +
                       num(off) + ", cb=" + num(cb) + ") ends at " + num(end) +
                       " which is outside the record (iSize=" + num(ctx.size) + ")");
            return false;
        };

        const bool bmi_inside = range_inside(off_bmi, cb_bmi, "BMI source");
        const bool bits_inside = range_inside(off_bits, cb_bits, "pixel bits source");
        (void)bits_inside;

        if (!bmi_inside) return;
        if (cb_bmi < BITMAPINFOHEADER_SIZE) {
            addRec(report, FindingCode::DibHeaderTooSmall, Severity::Error, ctx, cb_bmi,
                   BITMAPINFOHEADER_SIZE,
                   "cbBmiSrc=" + num(cb_bmi) + " is smaller than BITMAPINFOHEADER (" +
                       num(BITMAPINFOHEADER_SIZE) + " bytes); biWidth/biHeight/biBitCount unavailable");
            return;
        }

        const std::uint8_t* bmi = rec + off_bmi;
        const std::uint32_t bi_size = u32le(bmi + 0);
        const std::int32_t bi_width = static_cast<std::int32_t>(u32le(bmi + 4));
        const std::int32_t bi_height = static_cast<std::int32_t>(u32le(bmi + 8));
        const std::uint16_t bi_bit_count = u16le(bmi + 14);

        auditDibGeometry(report, ctx, cb_bits, bi_size, bi_width, bi_height, bi_bit_count);
    }

    void auditDibGeometry(Report& report, const RecCtx& ctx, std::uint32_t cb_bits,
                          std::uint32_t bi_size, std::int32_t bi_width, std::int32_t bi_height,
                          std::uint16_t bi_bit_count) {
        if (bi_width <= 0 || bi_height == 0 || bi_bit_count == 0) {
            addRec(report, FindingCode::DibDimensionInvalid, Severity::Warning, ctx,
                   static_cast<std::uint64_t>(static_cast<std::uint32_t>(bi_width)),
                   static_cast<std::uint64_t>(static_cast<std::uint32_t>(bi_height)),
                   "DIB geometry is invalid: biWidth=" + snum(bi_width) + " biHeight=" +
                       snum(bi_height) + " biBitCount=" + num(bi_bit_count) +
                       " biSize=" + num(bi_size));
            return;
        }

        const std::uint64_t width = static_cast<std::uint64_t>(bi_width);
        const std::uint64_t abs_height = bi_height < 0
                                             ? static_cast<std::uint64_t>(-static_cast<std::int64_t>(bi_height))
                                             : static_cast<std::uint64_t>(bi_height);
        const std::uint64_t bpp = static_cast<std::uint64_t>(bi_bit_count);

        std::uint64_t raw_bits = 0;
        const bool raw_mul_overflow = mulOverflowU64(width, bpp, raw_bits);

        // 4-byte (DWORD) aligned scanline stride: ((width*bpp + 31) / 32) * 4.
        const std::uint64_t stride = ((raw_bits + 31u) / 32u) * 4u;

        std::uint64_t total_bytes = 0;
        const bool total_mul_overflow = mulOverflowU64(stride, abs_height, total_bytes);

        const bool raw32_overflow = raw_bits > 0xFFFFFFFFULL;
        const bool stride32_overflow = stride > 0xFFFFFFFFULL;
        const bool total32_overflow = !total_mul_overflow && total_bytes > 0xFFFFFFFFULL;

        if (raw_mul_overflow || total_mul_overflow || raw32_overflow || stride32_overflow ||
            total32_overflow) {
            addRec(report, FindingCode::DibStrideOverflow, Severity::Critical, ctx, raw_bits, stride,
                   "DIB scanline stride arithmetic overflows 32-bit: biWidth=" + snum(bi_width) +
                       " biBitCount=" + num(bi_bit_count) + " biHeight=" + snum(bi_height) +
                       " -> biWidth*biBitCount=" + num(raw_bits) + " alignedStride=" + num(stride) +
                       " stride*|biHeight|=" +
                       (total_mul_overflow ? std::string("u64-overflow") : num(total_bytes)) +
                       "; the classic 32-bit multiplication wraps and can yield a tiny allocation "
                       "or an out-of-bounds scanline read/write");
            return;
        }

        if (total_bytes > static_cast<std::uint64_t>(cb_bits)) {
            addRec(report, FindingCode::DibStrideExceedsBits, Severity::Error, ctx, total_bytes,
                   cb_bits,
                   "DIB requires " + num(total_bytes) +
                       " bytes for 4-byte-aligned scanlines (stride=" + num(stride) +
                       " * |biHeight|=" + num(abs_height) + ") but cbBitsSrc=" + num(cb_bits) +
                       "; pixel data is shorter than the geometry demands (out-of-bounds read)");
        }
    }

    // -- Polygon audit ------------------------------------------------------

    void auditPolygon(Report& report, const RecCtx& ctx, std::uint32_t point_size) {
        ++polygon_audited_;
        const std::uint8_t* rec = data_ + ctx.offset;

        if (ctx.size < 32) {
            addRec(report, FindingCode::RecordPayloadTooShort, Severity::Error, ctx, ctx.size, 32,
                   "EMR_POLYPOLYGON fixed header (EMR + rclBounds + nPolygons + cptTotal) is 32 "
                   "bytes but iSize=" + num(ctx.size));
            return;
        }

        const std::uint32_t n_polygons = u32le(rec + 24);
        const std::uint32_t cpt_total = u32le(rec + 28);

        std::uint64_t point_bytes = 0;
        const bool point_mul_overflow = mulOverflowU64(cpt_total, point_size, point_bytes);
        const bool point32_overflow = point_bytes > 0xFFFFFFFFULL;

        std::uint64_t count_bytes = 0;
        const bool count_mul_overflow = mulOverflowU64(n_polygons, 4u, count_bytes);

        std::uint64_t required = 0;
        bool add_overflow = addOverflowU64(32u, point_bytes, required);
        add_overflow = add_overflow || addOverflowU64(required, count_bytes, required);

        if (point_mul_overflow || point32_overflow) {
            addRec(report, FindingCode::PolyPointCountOverflow, Severity::Critical, ctx, cpt_total,
                   point_size,
                   "polygon cptTotal=" + num(cpt_total) + " multiplied by single-point size " +
                       num(point_size) + " yields " + num(point_bytes) +
                       " bytes, which overflows 32-bit vertex-count arithmetic");
            return;
        }
        if (count_mul_overflow || add_overflow || required > ctx.size) {
            addRec(report, FindingCode::PolyDataTruncated, Severity::Error, ctx, required, ctx.size,
                   "EMR_POLYPOLYGON needs " + num(required) +
                       " bytes (32 fixed + cptTotal*" + num(point_size) +
                       " vertex bytes + nPolygons*4 count bytes) but record iSize=" + num(ctx.size));
            return;
        }

        // The acpt[] count array follows the cptTotal vertex records.
        const std::size_t count_offset = 32 + static_cast<std::size_t>(point_bytes);
        std::uint64_t summed = 0;
        for (std::uint32_t i = 0; i < n_polygons; ++i) {
            const std::uint32_t count = u32le(rec + count_offset + static_cast<std::size_t>(i) * 4u);
            summed += count;
        }
        if (summed != cpt_total) {
            addRec(report, FindingCode::PolyCountMismatch, Severity::Warning, ctx, summed, cpt_total,
                   "sum of EMR_POLYPOLYGON acpt polygon counts (" + num(summed) +
                       ") does not equal cptTotal (" + num(cpt_total) + ")");
        }
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------

bool Report::clean() const { return findings.empty(); }

bool Report::has_threats() const {
    for (const Finding& f : findings) {
        if (f.severity == Severity::Error || f.severity == Severity::Critical) return true;
    }
    return false;
}

std::size_t Report::count(FindingCode code) const {
    std::size_t n = 0;
    for (const Finding& f : findings) {
        if (f.code == code) ++n;
    }
    return n;
}

const char* Report::code_name(FindingCode code) {
    switch (code) {
        case FindingCode::Ok: return "Ok";
        case FindingCode::InputEmpty: return "InputEmpty";
        case FindingCode::InputTooShort: return "InputTooShort";
        case FindingCode::FirstRecordNotHeader: return "FirstRecordNotHeader";
        case FindingCode::BadSignature: return "BadSignature";
        case FindingCode::BadVersion: return "BadVersion";
        case FindingCode::HeaderSizeTooSmall: return "HeaderSizeTooSmall";
        case FindingCode::HeaderTruncated: return "HeaderTruncated";
        case FindingCode::HeaderBytesExceedsInput: return "HeaderBytesExceedsInput";
        case FindingCode::HeaderNHandlesZero: return "HeaderNHandlesZero";
        case FindingCode::RecordSizeTooSmall: return "RecordSizeTooSmall";
        case FindingCode::RecordSizeNotAligned: return "RecordSizeNotAligned";
        case FindingCode::RecordExceedsNBytes: return "RecordExceedsNBytes";
        case FindingCode::TruncatedRecord: return "TruncatedRecord";
        case FindingCode::RecordPayloadTooShort: return "RecordPayloadTooShort";
        case FindingCode::UnterminatedStream: return "UnterminatedStream";
        case FindingCode::RecordCountMismatch: return "RecordCountMismatch";
        case FindingCode::EofSizeLastMismatch: return "EofSizeLastMismatch";
        case FindingCode::ConsumedBytesMismatch: return "ConsumedBytesMismatch";
        case FindingCode::TrailingInputBytes: return "TrailingInputBytes";
        case FindingCode::FileReadError: return "FileReadError";
        case FindingCode::HandleIndexOutOfRange: return "HandleIndexOutOfRange";
        case FindingCode::HandleSlotOverwrite: return "HandleSlotOverwrite";
        case FindingCode::HandleUseAfterFree: return "HandleUseAfterFree";
        case FindingCode::HandleSelectUncreated: return "HandleSelectUncreated";
        case FindingCode::HandleDeleteUncreated: return "HandleDeleteUncreated";
        case FindingCode::HandleDoubleDelete: return "HandleDoubleDelete";
        case FindingCode::DibRangeOutOfRecord: return "DibRangeOutOfRecord";
        case FindingCode::DibHeaderTooSmall: return "DibHeaderTooSmall";
        case FindingCode::DibStrideOverflow: return "DibStrideOverflow";
        case FindingCode::DibStrideExceedsBits: return "DibStrideExceedsBits";
        case FindingCode::DibDimensionInvalid: return "DibDimensionInvalid";
        case FindingCode::PolyPointCountOverflow: return "PolyPointCountOverflow";
        case FindingCode::PolyDataTruncated: return "PolyDataTruncated";
        case FindingCode::PolyCountMismatch: return "PolyCountMismatch";
    }
    return "Unknown";
}

const char* Report::severity_name(Severity severity) {
    switch (severity) {
        case Severity::Info: return "INFO";
        case Severity::Warning: return "WARN";
        case Severity::Error: return "ERROR";
        case Severity::Critical: return "CRITICAL";
    }
    return "?";
}

std::string Report::to_text() const {
    std::ostringstream os;
    os << "EMF Static Audit Report\n";
    os << "input_bytes=" << stats.input_size
       << " header_nBytes=" << stats.header_bytes
       << " header_nRecords=" << stats.header_records
       << " header_nHandles=" << stats.header_handles
       << " header_iSize=" << stats.header_size << '\n';
    os << "records_visited=" << stats.records_visited
       << " reached_eof=" << (stats.reached_eof ? "yes" : "no")
       << " consumed_bytes=" << stats.consumed_bytes << '\n';
    os << "handles: created=" << stats.objects_created
       << " select=" << stats.select_object_calls
       << " stock_select=" << stats.stock_object_selects
       << " delete=" << stats.delete_object_calls << '\n';
    os << "dib_records=" << stats.dib_records_audited
       << " polygon_records=" << stats.polygon_records_audited << '\n';
    os << "findings=" << findings.size() << '\n';

    if (findings.empty()) {
        os << "RESULT: CLEAN - no structural or memory-corruption indicators detected.\n";
        return os.str();
    }

    for (const Finding& f : findings) {
        os << '[' << severity_name(f.severity) << "] " << code_name(f.code);
        if (f.record_type != 0) {
            os << " record=" << hex32(f.record_type) << "(" << recordTypeName(f.record_type) << ")";
        }
        os << " ordinal=" << f.record_index << " offset=" << f.record_offset << '\n';
        os << "    " << f.message << '\n';
    }
    return os.str();
}

std::string Report::to_json() const {
    std::ostringstream os;
    os << '{'
       << "\"tool\":\"emf_audit\",\"schema_version\":1,"
       << "\"summary\":{"
       << "\"input_bytes\":" << stats.input_size << ','
       << "\"header_n_bytes\":" << stats.header_bytes << ','
       << "\"header_n_records\":" << stats.header_records << ','
       << "\"header_n_handles\":" << static_cast<unsigned>(stats.header_handles) << ','
       << "\"header_i_size\":" << stats.header_size << ','
       << "\"records_visited\":" << stats.records_visited << ','
       << "\"reached_eof\":" << (stats.reached_eof ? "true" : "false") << ','
       << "\"consumed_bytes\":" << stats.consumed_bytes << ','
       << "\"objects_created\":" << stats.objects_created << ','
       << "\"select_object_calls\":" << stats.select_object_calls << ','
       << "\"stock_object_selects\":" << stats.stock_object_selects << ','
       << "\"delete_object_calls\":" << stats.delete_object_calls << ','
       << "\"dib_records_audited\":" << stats.dib_records_audited << ','
       << "\"polygon_records_audited\":" << stats.polygon_records_audited << ','
       << "\"finding_count\":" << findings.size() << ','
       << "\"has_threats\":" << (has_threats() ? "true" : "false")
       << "},\"findings\":[";

    for (std::size_t i = 0; i < findings.size(); ++i) {
        const Finding& f = findings[i];
        if (i != 0) os << ',';
        os << '{'
           << "\"code\":\"" << code_name(f.code) << "\","
           << "\"severity\":\"" << severity_name(f.severity) << "\","
           << "\"record_offset\":" << f.record_offset << ','
           << "\"record_type\":" << f.record_type << ','
           << "\"record_type_hex\":\"" << hex32(f.record_type) << "\","
           << "\"record_index\":" << f.record_index << ','
           << "\"value_a\":" << f.value_a << ','
           << "\"value_b\":" << f.value_b << ','
           << "\"message\":\"" << jsonEscape(f.message) << "\""
           << '}';
    }
    os << "]}";
    return os.str();
}

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

Report audit_emf(const std::uint8_t* data, std::size_t size) {
    Auditor auditor(data, size);
    return auditor.run();
}

Report audit_emf(const std::vector<std::uint8_t>& bytes) {
    return audit_emf(bytes.data(), bytes.size());
}

Report audit_emf_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        Report report;
        Finding finding;
        finding.code = FindingCode::FileReadError;
        finding.severity = Severity::Error;
        finding.message = "cannot open EMF file for reading: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }

    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
    if (file.bad()) {
        Report report;
        Finding finding;
        finding.code = FindingCode::FileReadError;
        finding.severity = Severity::Error;
        finding.message = "failed while reading EMF file: " + path;
        report.findings.push_back(std::move(finding));
        return report;
    }
    return audit_emf(bytes);
}

} // namespace emf_audit
