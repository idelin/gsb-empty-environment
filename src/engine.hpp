#pragma once

#include "iso9660scan/iso9660_scan.hpp"

#include "detail.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace iso9660scan {

struct SuspEntry {
    std::string sig;
    std::uint8_t length = 0;
    std::uint8_t version = 0;
    std::uint64_t offset = 0;  // absolute offset of the entry header
    std::vector<std::uint8_t> payload;
};

struct CeRef {
    std::uint64_t entry_offset = 0;
    std::uint32_t block_le = 0, block_be = 0;
    std::uint32_t offset_le = 0, offset_be = 0;
    std::uint32_t length_le = 0, length_be = 0;
    bool block_mismatch = false;
    bool offset_mismatch = false;
    bool length_mismatch = false;
};

struct LinkRef {
    std::string kind;  // "CL" or "PL"
    std::uint64_t entry_offset = 0;
    std::uint32_t target_le = 0, target_be = 0;
    bool mismatch = false;
    std::string record_role;  // normal / dotdot / dot / ce
};

struct NmRef {
    std::uint64_t entry_offset = 0;
    std::uint64_t name_offset = 0;  // absolute offset of first name byte
    std::uint8_t flags = 0;
    std::vector<std::uint8_t> name;
};

struct SlComponent {
    std::uint8_t flags = 0;
    std::uint8_t length = 0;
    std::uint64_t text_offset = 0;
    std::vector<std::uint8_t> text;
};

struct SlRef {
    std::uint64_t entry_offset = 0;
    std::uint8_t flags = 0;
    std::vector<SlComponent> components;
};

struct SuspParseResult {
    std::vector<SuspEntry> entries;
    std::vector<CeRef> ces;
    std::vector<LinkRef> links;
    std::vector<NmRef> nms;
    std::vector<SlRef> sls;
    bool has_sp = false;
    bool sp_magic_ok = false;
    bool has_re = false;
    bool malformed = false;
};

struct DirRecord {
    std::uint64_t offset = 0;
    std::uint32_t index = 0;
    std::uint8_t rec_len = 0;
    std::uint8_t ext_attr_len = 0;
    std::uint32_t extent_le = 0, extent_be = 0;
    bool extent_mismatch = false;
    std::uint32_t size_le = 0, size_be = 0;
    bool size_mismatch = false;
    std::uint8_t flags = 0;
    std::uint8_t file_id_len = 0;
    std::vector<std::uint8_t> file_id;
    std::uint64_t sua_offset = 0;
    std::uint32_t sua_len = 0;
    SuspParseResult susp;
};

struct PathEntry {
    std::uint32_t index = 0;  // 1-based path-table record number
    std::uint8_t id_len = 0;
    std::uint8_t ext_attr = 0;
    std::uint32_t extent = 0;
    std::uint16_t parent = 0;
    std::vector<std::uint8_t> name;
    std::uint64_t offset = 0;
};

struct GEdge {
    std::uint32_t from = 0;
    std::uint32_t to = 0;
    std::string kind;  // "child", "child+CL", "CL", "PL"
    std::string via;
    std::string record_role;
    SourceLocation loc;
};

struct Claim {
    std::uint64_t start_sector = 0;
    std::uint64_t end_sector = 0;  // exclusive
    std::uint32_t lba = 0;
    std::uint32_t byte_len = 0;
    bool is_dir = true;
    int role = 1;  // 0 file, 1 normal dir, 2 dot, 3 dotdot, 4 vd root
    std::string label;
    std::string path;
    SourceLocation loc;
};

struct DirTask {
    std::uint32_t lba = 0;
    std::uint32_t data_length = 0;
    std::string path;
    std::uint32_t depth = 0;
    std::uint32_t parent_lba = 0;
    SourceLocation origin;
};

class Engine {
public:
    Engine(const std::uint8_t* data, std::size_t size, ScanOptions options);
    ScanResult run();

private:
    const std::uint8_t* img_;
    std::size_t size_;
    ScanOptions opt_;
    ScanResult result_;
    std::vector<Finding> findings_;
    std::vector<GEdge> edges_;
    std::vector<Claim> claims_;
    std::vector<PathEntry> pt_l_;
    std::vector<PathEntry> pt_m_;
    std::unordered_map<std::uint32_t, std::string> path_label_by_lba_;
    std::unordered_set<std::uint32_t> re_nodes_;
    std::unordered_set<std::pair<std::uint64_t, std::uint64_t>, detail::PairU64Hash> ce_done_;
    std::unordered_set<std::pair<std::uint64_t, std::uint64_t>, detail::PairU64Hash> ce_active_;
    std::unordered_set<std::string> cycle_signatures_;
    std::size_t ce_hops_ = 0;
    bool budget_hit_ = false;

    const std::uint8_t* ptr_at(std::uint64_t offset, std::size_t length) const;
    std::uint64_t sector_byte_base(std::uint32_t lba) const;
    SourceLocation location_at(std::uint64_t offset, std::string label) const;

    void add_finding(Finding finding);
    void add_budget_note_once();
    void report_endian_mismatch(const char* field, std::uint64_t field_offset,
                                std::uint32_t le_value, std::uint32_t be_value,
                                const SourceLocation& context,
                                const std::string& path = {});
    void check_range_arithmetic(std::uint32_t lba, std::uint32_t offset,
                                std::uint32_t length, std::uint64_t byte_end,
                                std::uint64_t sector_end,
                                const SourceLocation& location,
                                const char* context_name);

    void parse_volume_descriptors();
    void parse_volume(std::uint32_t lba, std::uint64_t offset, std::uint8_t type);
    void inspect_root_record(std::uint64_t root_offset, VolumeInfo& volume);
    std::vector<PathEntry> parse_path_table(std::uint32_t lba, std::uint32_t table_size,
                                           bool big_endian, const SourceLocation& context);
    void cross_check_path_tables(const SourceLocation& context);

    SuspParseResult parse_susp_stream(std::uint64_t start, std::uint32_t length,
                                      std::uint32_t owner_lba,
                                      const std::string& owner_path,
                                      std::uint32_t dir_depth,
                                      const SourceLocation& context);
    DirRecord parse_directory_record(std::uint64_t offset, std::uint64_t limit,
                                     std::uint32_t index, std::uint32_t owner_lba,
                                     const std::string& owner_path, std::uint32_t dir_depth,
                                     const std::string& record_role);
    void analyze_nm(const NmRef& nm, const std::string& owner_path);
    void analyze_sl(const SlRef& sl, std::uint32_t dir_depth,
                    const std::string& owner_path);
    void expand_ce(const CeRef& ce, std::uint32_t owner_lba,
                   const std::string& owner_path, std::uint32_t dir_depth,
                   const SourceLocation& origin,
                   std::vector<SourceLocation>* chain);

    void register_claim(std::uint32_t lba, std::uint32_t byte_length, bool is_dir,
                        int role, const std::string& label, const std::string& path,
                        const SourceLocation& location);
    void expand_directory_tree();
    std::vector<DirTask> process_directory_stream(const DirTask& task);
    void detect_child_graph_cycles();
    void detect_relocation_pointer_cycles();
    void emit_graph_cycle(const std::vector<std::uint32_t>& cycle_nodes,
                          const std::vector<std::size_t>& cycle_edges,
                          bool relocation_analysis);
    void analyze_sector_overlaps();
    void finalize_result();
};

}  // namespace iso9660scan
