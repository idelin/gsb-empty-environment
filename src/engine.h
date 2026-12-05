#ifndef LMDB_AUDIT_SRC_ENGINE_H
#define LMDB_AUDIT_SRC_ENGINE_H

#include "lmdb_audit/audit_result.h"
#include "image.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace lmdb_audit {
namespace internal {

enum class MetaDialect { Lmdb09 = 0, Flat64 = 1 };

struct MetaInfo {
    bool prefix_readable = false;
    bool magic_ok = false;
    MetaDialect dialect = MetaDialect::Lmdb09;
    uint64_t base = 0;          // absolute image offset of this meta record
    uint64_t psize = 0;
    uint64_t txnid = 0;
    uint64_t last_pg = 0;
    uint32_t free_root = 0;
    uint32_t main_root = 0;
    uint64_t free_depth = 0;
    uint64_t main_depth = 0;
    size_t psize_field_off = 0; // absolute offset of the psize value
    size_t txnid_field_off = 0;
    size_t free_root_field_off = 0;
    size_t main_root_field_off = 0;
    size_t free_depth_field_off = 0;
    size_t main_depth_field_off = 0;
};

struct Edge {
    uint64_t pgno = 0;
    uint32_t depth = 1;
    uint64_t edge_offset = 0;  // absolute offset of the pgno field in the image
};

struct PageRange {
    uint64_t start = 0;
    uint64_t end = 0;
};

class Engine {
public:
    Engine(const Image& image, const AuditOptions& options);

    AuditReport run();

    void add_finding(const std::string& code, uint64_t page, uint64_t offset,
                     const std::string& message,
                     Severity severity = Severity::Error);

private:
    const Image& image_;
    AuditOptions options_;

    std::vector<Finding> findings_;
    std::set<std::string> dedup_keys_;

    MetaInfo metas_[2];
    int active_meta_ = -1;
    std::string layout_name_ = "lmdb09";

    // Physical pages that belong to the reachable database image: meta pages
    // 0/1 plus every validated branch/leaf/sub page of FREE/MAIN/sub trees.
    std::set<uint64_t> live_pages_;
    // Pages reached through F_BIGDATA overflow chains.
    std::set<uint64_t> overflow_pages_;
    // Page numbers whose content has already been structurally audited.
    std::set<uint64_t> audited_pages_;
    // pgno -> owning tree tag ("meta", "free", "main", "sub:<key>").
    std::map<uint64_t, std::string> owner_;

    uint64_t pages_visited_ = 0;
    uint64_t slots_checked_ = 0;
    uint64_t nodes_checked_ = 0;
    uint64_t subdb_count_ = 0;
    bool budget_exceeded_ = false;

    uint64_t psize() const;

    MetaDialect detect_dialect() const;
    void parse_meta(int meta_index, MetaDialect dialect);
    void audit_meta_phase();

    void walk_root(uint64_t root, uint32_t depth, const std::string& owner,
                   const char* cycle_code, uint64_t root_ref_offset);

    // Validates one branch/leaf page and returns its outgoing child edges.
    std::vector<Edge> audit_tree_page(uint64_t pgno, uint64_t base);

    void walk_overflow(uint64_t start_pgno, uint64_t reference_offset);
    void decode_subdata(uint64_t data_offset, uint32_t record_size,
                        const uint8_t* key, uint16_t key_size, uint64_t page);

    void check_budget();
};

std::string hex_u64(uint64_t value);
std::string sanitize_tag(const std::string& raw);

}  // namespace internal
}  // namespace lmdb_audit

#endif  // LMDB_AUDIT_SRC_ENGINE_H
