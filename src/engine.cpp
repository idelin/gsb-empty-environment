#include "engine.h"

#include "lmdb_audit/lmdb_format.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace lmdb_audit {

AuditReport audit_bytes(const uint8_t* data, size_t size, const AuditOptions& options) {
    AuditReport report;
    try {
        internal::Image image(data, size);
        internal::Engine engine(image, options);
        report = engine.run();
    } catch (const std::exception& ex) {
        report.findings.clear();
        report.findings.push_back({codes::kInternalError, Severity::Error, 0, 0,
                                  std::string("auditor internal failure: ") + ex.what()});
    } catch (...) {
        report.findings.push_back({codes::kInternalError, Severity::Error, 0, 0,
                                    "auditor internal failure: unknown exception"});
    }
    return report;
}

AuditReport audit_file(const std::string& path, const AuditOptions& options) {
    AuditReport report;
    report.source_path = path;

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        report.load_ok = false;
        report.findings.push_back({codes::kFileReadError, Severity::Error, 0, 0,
                                   "cannot open file: " + path});
        return report;
    }

    file.seekg(0, std::ios::end);
    std::streamoff length = file.tellg();
    if (length < 0) {
        report.load_ok = false;
        report.findings.push_back({codes::kFileReadError, Severity::Error, 0, 0,
                                   "cannot determine file size: " + path});
        return report;
    }

    uint64_t file_size = static_cast<uint64_t>(length);
    if (file_size > options.max_file_bytes) {
        report.load_ok = false;
        report.findings.push_back({codes::kFileTooLarge, Severity::Error, 0, 0,
                                   "file size " + std::to_string(file_size) +
                                       " exceeds max_file_bytes " +
                                       std::to_string(options.max_file_bytes)});
        return report;
    }

    std::vector<uint8_t> buffer(static_cast<size_t>(file_size));
    if (file_size != 0) {
        file.seekg(0, std::ios::beg);
        file.read(reinterpret_cast<char*>(buffer.data()),
                  static_cast<std::streamsize>(file_size));
        if (!file) {
            report.load_ok = false;
            report.findings.push_back({codes::kFileReadError, Severity::Error, 0, 0,
                                       "short read while loading: " + path});
            return report;
        }
    }

    report = audit_bytes(buffer.data(), buffer.size(), options);
    report.source_path = path;
    return report;
}

namespace internal {

using namespace fmt;

std::string hex_u64(uint64_t value) {
    std::ostringstream out;
    out << "0x" << std::hex << value;
    return out.str();
}

std::string sanitize_tag(const std::string& raw) {
    std::string tag;
    tag.reserve(std::min<size_t>(raw.size(), 64));
    for (char ch : raw) {
        unsigned char uc = static_cast<unsigned char>(ch);
        if (std::isalnum(uc) || ch == '-' || ch == '_' || ch == '.' || ch == ':') {
            tag.push_back(ch);
        } else {
            tag.push_back('_');
        }
        if (tag.size() >= 64) break;
    }
    if (tag.empty()) tag = "unnamed";
    return tag;
}

Engine::Engine(const Image& image, const AuditOptions& options)
    : image_(image), options_(options) {}

uint64_t Engine::psize() const {
    if (active_meta_ >= 0) return metas_[active_meta_].psize;
    return 0;
}

void Engine::add_finding(const std::string& code, uint64_t page, uint64_t offset,
                         const std::string& message, Severity severity) {
    if (severity == Severity::Warning && !options_.report_warnings) return;
    std::string key = code + "|" + std::to_string(page) + "|" + std::to_string(offset);
    if (!dedup_keys_.insert(key).second) return;
    findings_.push_back({code, severity, page, offset, message});
}

MetaDialect Engine::detect_dialect() const {
    // Deterministic layout selection.  The canonical lmdb09 profile is the
    // default and is accepted when its defining psize word (FREE_DBI.md_pad,
    // u32 at meta+24) is a power-of-two inside the LMDB 0.9 u16-offset range
    // and both root fields look like real page numbers.  The flat64 dialect
    // (explicit u64 mm_psize) is only chosen when the canonical gate fails but
    // the flat fields are self-consistent.  Anything else falls back to
    // lmdb09 so the meta validator reports the precise malformed fields.
    uint32_t magic = 0;
    image_.read_u32(kMetaMagicOff, magic);
    (void)magic;

    uint32_t canonical_psize = 0;
    uint32_t canonical_free_root = 0;
    uint32_t canonical_main_root = 0;
    image_.read_u32(kMetaPsizeOff, canonical_psize);
    image_.read_u32(kMetaFreeRootOff, canonical_free_root);
    image_.read_u32(kMetaMainRootOff, canonical_main_root);
    bool canonical_ok = is_power_of_two(canonical_psize) &&
                        canonical_psize >= kMinPageSize &&
                        canonical_psize <= kCanonicalMaxPageSize &&
                        canonical_free_root >= 2 && canonical_main_root >= 2;
    if (canonical_ok) return MetaDialect::Lmdb09;

    uint64_t flat_psize = 0;
    uint32_t flat_free_root = 0;
    uint32_t flat_main_root = 0;
    image_.read_u64(kFlatPsizeOff, flat_psize);
    image_.read_u32(kFlatFreeRootOff, flat_free_root);
    image_.read_u32(kFlatMainRootOff, flat_main_root);
    bool flat_ok = is_power_of_two(flat_psize) && flat_psize >= kMinPageSize &&
                   flat_free_root >= 2 && flat_main_root >= 2;
    if (flat_ok) return MetaDialect::Flat64;

    return MetaDialect::Lmdb09;
}

void Engine::parse_meta(int meta_index, MetaDialect dialect) {
    MetaInfo info;
    info.dialect = dialect;

    uint64_t base = 0;
    if (meta_index == 1) {
        uint64_t first_psize = metas_[0].psize != 0 ? metas_[0].psize : 4096;
        uint64_t computed = 0;
        Image::PageAddress address = image_.page_address(1, first_psize, computed);
        if (address == Image::PageAddress::MulWrap) {
            add_finding(codes::kPgnoMulWrap, 1, computed,
                        "meta page 1 address pgno=1 * mm_psize=" +
                            std::to_string(first_psize) + " wraps uint64");
            return;
        }
        if (address == Image::PageAddress::OutOfBounds) {
            add_finding(codes::kMetaPageUnreadable, 1, computed,
                        "meta page 1 at offset " + std::to_string(computed) +
                            " is outside image size " + std::to_string(image_.size()));
            return;
        }
        base = computed;
    }
    info.base = base;

    uint32_t magic = 0;
    if (!image_.read_u32(static_cast<size_t>(base) + kMetaMagicOff, magic)) {
        add_finding(codes::kMetaPageUnreadable, meta_index, base,
                    "meta page " + std::to_string(meta_index) + " header truncated");
        return;
    }
    info.prefix_readable = true;
    info.magic_ok = (magic == kMdbMagic);
    if (!info.magic_ok) {
        add_finding(codes::kMetaBadMagic, meta_index,
                    static_cast<uint64_t>(base) + kMetaMagicOff,
                    "meta page " + std::to_string(meta_index) + " magic=" +
                        hex_u64(magic) + " expected 0xBEEFC0DE");
    }

    auto rd32 = [&](size_t off, uint32_t& value) {
        image_.read_u32(static_cast<size_t>(base) + off, value);
    };
    auto rd64 = [&](size_t off, uint64_t& value) {
        image_.read_u64(static_cast<size_t>(base) + off, value);
    };

    if (dialect == MetaDialect::Lmdb09) {
        uint32_t psize32 = 0;
        rd32(kMetaPsizeOff, psize32);
        info.psize = psize32;
        rd64(kMetaTxnidOff, info.txnid);
        rd64(kMetaLastPgOff, info.last_pg);
        rd32(kMetaFreeRootOff, info.free_root);
        rd32(kMetaMainRootOff, info.main_root);
        rd64(kMetaFreeDepthOff, info.free_depth);
        rd64(kMetaMainDepthOff, info.main_depth);
        info.psize_field_off = base + kMetaPsizeOff;
        info.txnid_field_off = base + kMetaTxnidOff;
        info.free_root_field_off = base + kMetaFreeRootOff;
        info.main_root_field_off = base + kMetaMainRootOff;
        info.free_depth_field_off = base + kMetaFreeDepthOff;
        info.main_depth_field_off = base + kMetaMainDepthOff;
    } else {
        rd64(kFlatPsizeOff, info.psize);
        rd64(kFlatTxnidOff, info.txnid);
        rd64(kFlatLastPgOff, info.last_pg);
        rd32(kFlatFreeRootOff, info.free_root);
        rd32(kFlatMainRootOff, info.main_root);
        rd64(kFlatFreeDepthOff, info.free_depth);
        rd64(kFlatMainDepthOff, info.main_depth);
        info.psize_field_off = base + kFlatPsizeOff;
        info.txnid_field_off = base + kFlatTxnidOff;
        info.free_root_field_off = base + kFlatFreeRootOff;
        info.main_root_field_off = base + kFlatMainRootOff;
        info.free_depth_field_off = base + kFlatFreeDepthOff;
        info.main_depth_field_off = base + kFlatMainDepthOff;
    }

    metas_[meta_index] = info;
}

void Engine::audit_meta_phase() {
    MetaDialect dialect = detect_dialect();
    layout_name_ = (dialect == MetaDialect::Flat64) ? "flat64" : "lmdb09";

    parse_meta(0, dialect);
    parse_meta(1, dialect);

    int best = -1;
    for (int i = 0; i < 2; ++i) {
        if (!metas_[i].magic_ok) continue;
        if (best == -1 || metas_[i].txnid > metas_[best].txnid ||
            (metas_[i].txnid == metas_[best].txnid && i > best)) {
            best = i;
        }
    }
    if (best == -1) {
        add_finding(codes::kMetaLayoutUnknown, 0, 0,
                    "neither dual meta page carries a valid LMDB magic; "
                    "cannot establish page size or tree roots");
        return;
    }
    active_meta_ = best;
    const MetaInfo& active = metas_[best];

    if (!is_power_of_two(active.psize) || active.psize < kMinPageSize) {
        add_finding(codes::kMetaBadPagesize, static_cast<uint64_t>(best),
                    active.psize_field_off,
                    "mm_psize=" + std::to_string(active.psize) +
                        " is not a power of two >= " + std::to_string(kMinPageSize));
    } else if (active.psize > kCanonicalMaxPageSize) {
        add_finding(codes::kMetaPagesizeUnsafe, static_cast<uint64_t>(best),
                    active.psize_field_off,
                    "mm_psize=" + std::to_string(active.psize) +
                        " exceeds the LMDB 0.9 u16 page-offset range (" +
                        std::to_string(kCanonicalMaxPageSize) + ")");
    }

    for (int i = 0; i < 2; ++i) {
        if (i == best || !metas_[i].magic_ok) continue;
        if (metas_[i].psize != active.psize) {
            add_finding(codes::kMetaPagesizeMismatch, static_cast<uint64_t>(i),
                        metas_[i].psize_field_off,
                        "meta page " + std::to_string(i) + " psize=" +
                            std::to_string(metas_[i].psize) + " differs from active meta psize=" +
                            std::to_string(active.psize));
        }
    }

    if (active.free_depth > options_.max_tree_depth) {
        add_finding(codes::kMetaDepthBomb, static_cast<uint64_t>(best),
                    active.free_depth_field_off,
                    "FREE_DBI md_depth=" + std::to_string(active.free_depth) +
                        " exceeds limit " + std::to_string(options_.max_tree_depth));
    }
    if (active.main_depth > options_.max_tree_depth) {
        add_finding(codes::kMetaDepthBomb, static_cast<uint64_t>(best),
                    active.main_depth_field_off,
                    "MAIN_DBI md_depth=" + std::to_string(active.main_depth) +
                        " exceeds limit " + std::to_string(options_.max_tree_depth));
    }

    if (active.free_root < 2) {
        add_finding(codes::kMetaRootInvalid, active.free_root,
                    active.free_root_field_off,
                    "FREE_DBI root page " + std::to_string(active.free_root) +
                        " must be >= 2 (pages 0/1 are meta pages)");
    }
    if (active.main_root < 2) {
        add_finding(codes::kMetaRootInvalid, active.main_root,
                    active.main_root_field_off,
                    "MAIN_DBI root page " + std::to_string(active.main_root) +
                        " must be >= 2 (pages 0/1 are meta pages)");
    }

    if (active.free_root >= 2 && active.free_root == active.main_root) {
        add_finding(codes::kDbAliasFreeMain, active.free_root,
                    active.main_root_field_off,
                    "MAIN_DBI and FREE_DBI share physical root page " +
                        std::to_string(active.free_root) +
                        " (alias conflict; the two B-trees must own disjoint pages)");
    }

    live_pages_.insert(0);
    live_pages_.insert(1);
    owner_[0] = "meta";
    owner_[1] = "meta";
}

void Engine::check_budget() {
    if (!budget_exceeded_ && pages_visited_ > options_.max_pages_visited) {
        budget_exceeded_ = true;
        add_finding(codes::kTraversalBudget, 0, 0,
                    "visited page budget " +
                        std::to_string(options_.max_pages_visited) + " exceeded");
    }
}

void Engine::walk_root(uint64_t root, uint32_t depth, const std::string& owner,
                       const char* cycle_code, uint64_t root_ref_offset) {
    if (budget_exceeded_) return;

    auto owner_it = owner_.find(root);
    if (owner_it != owner_.end() && owner_it->second != owner) {
        add_finding(codes::kPageAliasConflict, root, root_ref_offset,
                    "root page " + std::to_string(root) + " is already owned by '" +
                        owner_it->second + "' but is referenced by '" + owner + "'");
    }
    owner_[root] = owner;

    std::set<uint64_t> seen;
    struct Frame {
        uint64_t pgno;
        uint32_t depth;
    };
    std::vector<Frame> stack;
    seen.insert(root);
    stack.push_back({root, depth});

    while (!stack.empty()) {
        check_budget();
        if (budget_exceeded_) return;

        Frame frame = stack.back();
        stack.pop_back();

        if (audited_pages_.count(frame.pgno)) continue;

        uint64_t base = 0;
        Image::PageAddress address = image_.page_address(frame.pgno, psize(), base);
        if (address == Image::PageAddress::MulWrap) {
            add_finding(codes::kPgnoMulWrap, frame.pgno, base,
                        "pgno " + std::to_string(frame.pgno) + " * mm_psize=" +
                            std::to_string(psize()) + " wraps uint64");
            continue;
        }
        if (address == Image::PageAddress::OutOfBounds) {
            add_finding(codes::kPageOutOfBounds, frame.pgno, base,
                        "page " + std::to_string(frame.pgno) + " spans offset " +
                            std::to_string(base) + ".." +
                            std::to_string(base + psize()) +
                            " outside image size " + std::to_string(image_.size()));
            continue;
        }

        audited_pages_.insert(frame.pgno);
        live_pages_.insert(frame.pgno);
        owner_[frame.pgno] = owner;
        ++pages_visited_;

        std::vector<Edge> edges = audit_tree_page(frame.pgno, base);

        for (const Edge& edge : edges) {
            check_budget();
            if (budget_exceeded_) return;

            uint32_t child_depth = frame.depth + 1;
            if (child_depth > options_.max_tree_depth) {
                add_finding(codes::kTreeDepthExceeded, edge.pgno, edge.edge_offset,
                            "tree descent reaches depth " + std::to_string(child_depth) +
                                " at page " + std::to_string(edge.pgno) +
                                " (limit " + std::to_string(options_.max_tree_depth) + ")");
                continue;
            }

            if (seen.count(edge.pgno)) {
                add_finding(cycle_code, edge.pgno, edge.edge_offset,
                            "page graph cycle: page " + std::to_string(edge.pgno) +
                                " is reachable again from " + owner +
                                " (edge at offset " + std::to_string(edge.edge_offset) + ")");
                continue;
            }

            auto edge_owner = owner_.find(edge.pgno);
            if (edge_owner != owner_.end() && edge_owner->second != owner) {
                add_finding(codes::kPageAliasConflict, edge.pgno, edge.edge_offset,
                            "page " + std::to_string(edge.pgno) + " belongs to '" +
                                edge_owner->second + "' but is also referenced from '" +
                                owner + "'");
            }

            seen.insert(edge.pgno);
            owner_[edge.pgno] = owner;
            stack.push_back({edge.pgno, child_depth});
        }
    }
}

void Engine::walk_overflow(uint64_t start_pgno, uint64_t reference_offset) {
    if (budget_exceeded_) return;

    std::set<uint64_t> seen;
    uint64_t current = start_pgno;
    uint64_t link_offset = reference_offset;

    for (uint64_t steps = 0;; ++steps) {
        check_budget();
        if (budget_exceeded_) return;
        if (steps > options_.max_pages_visited) {
            add_finding(codes::kTraversalBudget, current, link_offset,
                        "overflow chain length exceeds budget");
            return;
        }

        if (seen.count(current)) {
            add_finding(codes::kCycleOverflow, current, link_offset,
                        "overflow page chain loops back to page " +
                            std::to_string(current));
            return;
        }
        seen.insert(current);
        overflow_pages_.insert(current);

        uint64_t base = 0;
        Image::PageAddress address = image_.page_address(current, psize(), base);
        if (address == Image::PageAddress::MulWrap) {
            add_finding(codes::kPgnoMulWrap, current, base,
                        "overflow pgno " + std::to_string(current) + " * mm_psize=" +
                            std::to_string(psize()) + " wraps uint64");
            return;
        }
        if (address == Image::PageAddress::OutOfBounds) {
            add_finding(codes::kPageOutOfBounds, current, base,
                        "overflow page " + std::to_string(current) +
                            " at offset " + std::to_string(base) + " is outside image");
            return;
        }

        uint16_t flags = 0;
        image_.read_u16(static_cast<size_t>(base) + kPageFlagsOff, flags);
        if ((flags & kPageOverflow) == 0) {
            if (live_pages_.count(current)) {
                add_finding(codes::kOverflowCoversLive, current, link_offset,
                            "F_BIGDATA overflow reference lands on live page " +
                                std::to_string(current) + " (flags=" + hex_u64(flags) + ")");
            } else {
                add_finding(codes::kOverflowBadType, current,
                            static_cast<uint64_t>(base) + kPageFlagsOff,
                            "overflow reference page " + std::to_string(current) +
                                " has flags=" + hex_u64(flags) +
                                " without P_OVERFLOW");
            }
            return;
        }

        if (live_pages_.count(current)) {
            add_finding(codes::kOverflowCoversLive, current,
                        static_cast<uint64_t>(base) + kPageFlagsOff,
                        "overflow page " + std::to_string(current) +
                            " shares its physical page with a live tree/meta page");
        }

        ++pages_visited_;

        uint32_t link = 0;
        image_.read_u32(static_cast<size_t>(base) + kOverflowLinkOff, link);
        if (link == 0) return;

        uint64_t next = link;
        link_offset = static_cast<uint64_t>(base) + kOverflowLinkOff;

        if (seen.count(next)) {
            add_finding(codes::kCycleOverflow, next, link_offset,
                        "overflow chain link at offset " + std::to_string(link_offset) +
                            " closes a cycle at page " + std::to_string(next));
            return;
        }
        if (live_pages_.count(next)) {
            add_finding(codes::kOverflowCoversLive, next, link_offset,
                        "overflow region link at offset " + std::to_string(link_offset) +
                            " covers live page " + std::to_string(next));
            return;
        }
        current = next;
    }
}

void Engine::decode_subdata(uint64_t data_offset, uint32_t record_size,
                            const uint8_t* key, uint16_t key_size, uint64_t page) {
    if (record_size < kDbSize || image_.span(static_cast<size_t>(data_offset), kDbSize) == nullptr) {
        add_finding(codes::kSubdbRecordInvalid, page, data_offset,
                    "F_SUBDATA node carries only " + std::to_string(record_size) +
                        " bytes; expected MDB_db record of " + std::to_string(kDbSize));
        return;
    }

    uint32_t db_flags = 0;
    uint64_t depth = 0;
    uint32_t root = 0;
    image_.read_u32(static_cast<size_t>(data_offset) + kDbFlagsOff, db_flags);
    image_.read_u64(static_cast<size_t>(data_offset) + kDbDepthOff, depth);
    image_.read_u32(static_cast<size_t>(data_offset) + kDbRootOff, root);
    ++subdb_count_;

    if (depth > options_.max_tree_depth) {
        add_finding(codes::kMetaDepthBomb, root, data_offset + kDbDepthOff,
                    "sub-database md_depth=" + std::to_string(depth) +
                        " exceeds limit " + std::to_string(options_.max_tree_depth));
    }
    if (root < 2) {
        add_finding(codes::kMetaRootInvalid, root, data_offset + kDbRootOff,
                    "F_SUBDATA embedded root page " + std::to_string(root) + " is invalid");
        return;
    }

    std::string key_text(reinterpret_cast<const char*>(key), key_size);
    std::string owner = "sub:" + sanitize_tag(key_text);
    walk_root(root, 1, owner, codes::kCycleSubdb, data_offset + kDbRootOff);
}

std::vector<Edge> Engine::audit_tree_page(uint64_t pgno, uint64_t base) {
    std::vector<Edge> edges;
    const uint64_t page_size = psize();

    uint16_t flags = 0;
    uint16_t lower = 0;
    uint16_t upper = 0;
    uint64_t header_pgno = 0;
    image_.read_u16(static_cast<size_t>(base) + kPageFlagsOff, flags);
    image_.read_u16(static_cast<size_t>(base) + kPageLowerOff, lower);
    image_.read_u16(static_cast<size_t>(base) + kPageUpperOff, upper);
    image_.read_u64(static_cast<size_t>(base) + kPagePgnoOff, header_pgno);

    if (header_pgno != pgno) {
        add_finding(codes::kPagePgnoMismatch, pgno, base + kPagePgnoOff,
                    "mp_pgno=" + std::to_string(header_pgno) +
                        " does not match referenced page number " + std::to_string(pgno));
    }

    bool is_branch = (flags & kPageBranch) != 0;
    bool is_leaf = (flags & (kPageLeaf | kPageLeaf2 | kPageSubp)) != 0;
    bool is_overflow = (flags & kPageOverflow) != 0;

    if (is_overflow && !is_branch && !is_leaf) {
        add_finding(codes::kPageBadType, pgno, base + kPageFlagsOff,
                    "tree traversal reached P_OVERFLOW page with flags=" +
                        hex_u64(flags));
        return edges;
    }
    if (!is_branch && !is_leaf) {
        add_finding(codes::kPageBadType, pgno, base + kPageFlagsOff,
                    "page flags=" + hex_u64(flags) +
                        " contain neither P_BRANCH nor P_LEAF/P_SUBP");
        return edges;
    }

    if (lower < kPagePtrsOff || static_cast<uint64_t>(lower) > page_size) {
        add_finding(codes::kSlotTableOutOfBounds, pgno, base + kPageLowerOff,
                    "mp_lower=" + std::to_string(lower) +
                        " is outside slot-table range [16," +
                        std::to_string(page_size) + "]");
    }
    if (upper < kPageHeaderSize || static_cast<uint64_t>(upper) > page_size) {
        add_finding(codes::kPageGeometryInvalid, pgno, base + kPageUpperOff,
                    "mp_upper=" + std::to_string(upper) +
                        " is outside page [16," + std::to_string(page_size) + "]");
    }
    if (lower > upper) {
        add_finding(codes::kPageGeometryInvalid, pgno, base + kPageLowerOff,
                    "mp_lower=" + std::to_string(lower) + " > mp_upper=" +
                        std::to_string(upper) + " (inverted free-space bounds)");
    }

    uint32_t slot_count = (lower >= kPagePtrsOff)
                              ? static_cast<uint32_t>((lower - kPagePtrsOff) / 2)
                              : 0;

    struct NodeRange {
        uint64_t start;
        uint64_t end;
    };
    std::vector<NodeRange> node_ranges;

    for (uint32_t slot = 0; slot < slot_count; ++slot) {
        uint64_t slot_offset = base + kPagePtrsOff + static_cast<uint64_t>(2) * slot;
        uint16_t node_offset = 0;
        if (!image_.read_u16(static_cast<size_t>(slot_offset), node_offset)) {
            add_finding(codes::kSlotTableOutOfBounds, pgno, slot_offset,
                        "slot " + std::to_string(slot) + " entry is unreadable");
            continue;
        }
        ++slots_checked_;

        if (node_offset < kPagePtrsOff ||
            static_cast<uint64_t>(node_offset) + kNodeHeaderSize > page_size) {
            add_finding(codes::kSlotOffsetOutOfRange, pgno, slot_offset,
                        "slot[" + std::to_string(slot) + "] node offset " +
                            std::to_string(node_offset) +
                            " is outside the page node area [16," +
                            std::to_string(page_size) + ")");
            continue;
        }

        uint64_t node_abs = base + node_offset;
        uint16_t mn_lo = 0;
        uint16_t mn_hi = 0;
        uint16_t mn_flags = 0;
        uint16_t mn_ksize = 0;
        if (!image_.read_u16(static_cast<size_t>(node_abs + kNodeLoOff), mn_lo) ||
            !image_.read_u16(static_cast<size_t>(node_abs + kNodeHiOff), mn_hi) ||
            !image_.read_u16(static_cast<size_t>(node_abs + kNodeFlagsOff), mn_flags) ||
            !image_.read_u16(static_cast<size_t>(node_abs + kNodeKsizeOff), mn_ksize)) {
            add_finding(codes::kNodeHeaderOutOfBounds, pgno, node_abs,
                        "node header at in-page offset " +
                            std::to_string(node_offset) + " is truncated");
            continue;
        }
        ++nodes_checked_;

        if (is_branch) {
            // Branch nodes store the child pgno across mn_lo/mn_hi and, on
            // 64-bit builds, the top 16 bits in mn_flags.
            uint64_t child_pgno = static_cast<uint64_t>(mn_lo) |
                                  (static_cast<uint64_t>(mn_hi) << 16) |
                                  (static_cast<uint64_t>(mn_flags) << 32);
            uint64_t node_end = static_cast<uint64_t>(node_offset) + kNodeHeaderSize +
                                mn_ksize;
            if (node_end > page_size) {
                add_finding(codes::kNodeBodyOutOfBounds, pgno, node_abs + kNodeDataOff,
                            "branch node key extends to in-page offset " +
                                std::to_string(node_end) + " beyond page size " +
                                std::to_string(page_size));
            } else {
                node_ranges.push_back({node_offset, node_end});
            }
            edges.push_back({child_pgno, 0, node_abs + kNodeLoOff});
            continue;
        }

        // Leaf / SUBP / LEAF2 page.
        uint32_t data_size = static_cast<uint32_t>(mn_lo) |
                             (static_cast<uint32_t>(mn_hi) << 16);
        uint16_t node_flags = mn_flags;
        uint64_t inline_data_len =
            (node_flags & kNodeBigData) ? static_cast<uint64_t>(kOverflowRefWidth)
                                        : static_cast<uint64_t>(data_size);
        uint64_t node_end = static_cast<uint64_t>(node_offset) + kNodeHeaderSize +
                            mn_ksize + inline_data_len;

        if (node_end > page_size) {
            add_finding(codes::kNodeBodyOutOfBounds, pgno,
                        node_abs + kNodeDataOff + mn_ksize,
                        "node at offset " + std::to_string(node_offset) +
                            " extends to " + std::to_string(node_end) +
                            " beyond page size " + std::to_string(page_size) +
                            " (ksize=" + std::to_string(mn_ksize) +
                            ", rsize=" + std::to_string(data_size) + ")");
            continue;
        }
        node_ranges.push_back({node_offset, node_end});

        uint64_t data_abs = node_abs + kNodeDataOff + mn_ksize;
        const uint8_t* key_ptr =
            image_.span(static_cast<size_t>(node_abs + kNodeDataOff), mn_ksize);

        if ((node_flags & kNodeBigData) != 0) {
            uint32_t overflow_pgno = 0;
            image_.read_u32(static_cast<size_t>(data_abs), overflow_pgno);
            walk_overflow(overflow_pgno, data_abs);
        }

        if ((node_flags & kNodeSubData) != 0) {
            decode_subdata(data_abs, data_size, key_ptr, mn_ksize, pgno);
        }
    }

    // Overlap analysis: node byte ranges must be disjoint and must not collide
    // with the header/slot-array region [0, mp_lower).
    std::sort(node_ranges.begin(), node_ranges.end(),
              [](const NodeRange& a, const NodeRange& b) { return a.start < b.start; });

    for (const NodeRange& range : node_ranges) {
        if (range.start < lower) {
            add_finding(codes::kNodeOverlap, pgno, base + range.start,
                        "node at in-page offset " + std::to_string(range.start) +
                            " overlaps the slot array ending at mp_lower=" +
                            std::to_string(lower));
        }
    }

    uint64_t sweep_end = 0;
    for (const NodeRange& range : node_ranges) {
        if (range.start < sweep_end) {
            add_finding(codes::kNodeOverlap, pgno, base + range.start,
                        "node range [" + std::to_string(range.start) + "," +
                            std::to_string(range.end) + ") overlaps another node "
                            "(previous range ends at " + std::to_string(sweep_end) + ")");
        }
        sweep_end = std::max(sweep_end, range.end);
    }

    return edges;
}

AuditReport Engine::run() {
    AuditReport report;
    report.stats.file_size = image_.size();

    if (image_.size() == 0) {
        add_finding(codes::kFileEmpty, 0, 0, "image is empty (0 bytes)");
        report.findings = std::move(findings_);
        return report;
    }

    audit_meta_phase();

    // Tree geometry is only trustworthy when the active page size is a power
    // of two inside the accepted floor.  A huge power of two stays traversable
    // so the checked multiply can still report uint64 wrap; a non-power-of-two
    // or sub-floor size makes every page offset interpretation meaningless.
    bool geometry_trustworthy =
        active_meta_ >= 0 && is_power_of_two(metas_[active_meta_].psize) &&
        metas_[active_meta_].psize >= kMinPageSize;

    if (geometry_trustworthy) {
        const MetaInfo& active = metas_[active_meta_];
        if (active.free_root >= 2) {
            walk_root(active.free_root, 1, "free", codes::kCycleBranch,
                      active.free_root_field_off);
        }
        bool alias_roots = active.free_root >= 2 && active.free_root == active.main_root;
        if (!alias_roots && active.main_root >= 2) {
            walk_root(active.main_root, 1, "main", codes::kCycleBranch,
                      active.main_root_field_off);
        }
    }

    report.stats.meta_layout = layout_name_;
    report.stats.active_meta_page = active_meta_ < 0 ? 0 : static_cast<uint32_t>(active_meta_);
    if (active_meta_ >= 0) {
        const MetaInfo& active = metas_[active_meta_];
        report.stats.page_size = active.psize;
        report.stats.active_txnid = active.txnid;
        report.stats.free_root = active.free_root;
        report.stats.main_root = active.main_root;
    }
    report.stats.pages_visited = pages_visited_;
    report.stats.tree_pages = static_cast<uint64_t>(live_pages_.size());
    report.stats.overflow_pages = static_cast<uint64_t>(overflow_pages_.size());
    report.stats.slots_checked = slots_checked_;
    report.stats.nodes_checked = nodes_checked_;
    report.stats.subdb_count = subdb_count_;

    for (const Finding& finding : findings_) {
        if (finding.severity == Severity::Error) ++report.stats.error_count;
        if (finding.severity == Severity::Warning) ++report.stats.warning_count;
    }

    std::sort(findings_.begin(), findings_.end(), [](const Finding& a, const Finding& b) {
        if (a.offset != b.offset) return a.offset < b.offset;
        if (a.code != b.code) return a.code < b.code;
        return a.page < b.page;
    });

    report.findings = std::move(findings_);
    return report;
}

}  // namespace internal

bool AuditReport::passed() const { return !has_errors(); }

bool AuditReport::has_errors() const {
    for (const Finding& finding : findings) {
        if (finding.severity == Severity::Error) return true;
    }
    return false;
}

}  // namespace lmdb_audit
