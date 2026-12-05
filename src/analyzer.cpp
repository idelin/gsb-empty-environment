#include "analyzer.hpp"

#include "box_tree.hpp"
#include "byte_reader.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace heif_guard::detail {

using heif_guard::Diagnostic;
using heif_guard::DiagnosticCode;
using heif_guard::Limits;
using heif_guard::Report;
using heif_guard::Severity;

namespace {

struct ResolvedExtent {
  std::uint64_t start;
  std::uint64_t end; // exclusive
};

struct ItemInfo {
  std::uint32_t id;
  std::uint32_t type; // FourCC, 0 when the infe version does not carry one
  const BoxNode* node;
};

bool ranges_intersect(std::uint64_t a_lo, std::uint64_t a_hi,
                     std::uint64_t b_lo, std::uint64_t b_hi) {
  return a_lo < b_hi && b_lo < a_hi;
}

bool is_known_brand(std::uint32_t brand) {
  switch (brand) {
    case make_tag('m', 'i', 'f', '1'):
    case make_tag('m', 'i', 'f', '2'):
    case make_tag('m', 'i', 'f', '3'):
    case make_tag('h', 'e', 'i', 'c'):
    case make_tag('h', 'e', 'i', 'x'):
    case make_tag('h', 'e', 'i', 's'):
    case make_tag('h', 'e', 'v', 'c'):
    case make_tag('h', 'e', 'v', 'x'):
    case make_tag('h', 'e', 'v', 's'):
    case make_tag('a', 'v', 'i', 'f'):
    case make_tag('a', 'v', 'i', 's'):
    case make_tag('a', 'v', '0', '1'):
    case make_tag('j', 'p', 'e', 'g'):
      return true;
    default:
      return false;
  }
}

class Analyzer {
public:
  Analyzer(const std::uint8_t* data, std::size_t size, const Limits& limits)
      : data_(data), size_(size), limits_(limits) {}

  Report run() {
    Report report;
    if (data_ == nullptr || size_ == 0) {
      add(report, DiagnosticCode::kEmptyInput, Severity::kError, "/",
          "empty input: no ISO BMFF container bytes", 0, 0);
      finalize(report);
      return report;
    }

    build_box_tree(data_, size_, limits_, report.diagnostics, tree_);
    report.box_count = tree_.nodes.size();

    analyze_ftyp(report);

    const BoxNode* meta = find_top(make_tag('m', 'e', 't', 'a'));
    if (meta == nullptr) {
      add(report, DiagnosticCode::kMetaMissing, Severity::kError, "/",
          "top-level 'meta' FullBox is required for HEIF/AVIF item metadata",
          0, 0);
      finalize(report);
      return report;
    }

    analyze_meta(report, *meta);
    finalize(report);
    return report;
  }

private:
  const std::uint8_t* data_;
  std::size_t size_;
  const Limits& limits_;
  BoxTree tree_;

  std::vector<ItemInfo> items_;
  std::unordered_map<std::uint32_t, std::size_t> item_index_;
  std::unordered_map<std::uint32_t, std::vector<ResolvedExtent>> locations_;
  std::unordered_map<std::uint32_t, std::uint32_t> dimg_count_;
  std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> dimg_edges_;
  bool has_primary_ = false;
  std::uint32_t primary_id_ = 0;

  void add(Report& report, DiagnosticCode code, Severity severity,
           std::string location, std::string message, std::uint64_t offset = 0,
           std::uint64_t length = 0, std::uint32_t item_id = 0) const {
    Diagnostic diagnostic;
    diagnostic.code = code;
    diagnostic.severity = severity;
    diagnostic.code_text = heif_guard::code_token(code);
    diagnostic.message = std::move(message);
    diagnostic.location = std::move(location);
    diagnostic.offset = offset;
    diagnostic.length = length;
    diagnostic.item_id = item_id;
    report.diagnostics.push_back(std::move(diagnostic));
  }

  void finalize(Report& report) const {
    report.item_count = items_.size();
    for (const Diagnostic& diagnostic : report.diagnostics) {
      if (diagnostic.severity == Severity::kError ||
          diagnostic.severity == Severity::kCritical) {
        report.admissible = false;
        return;
      }
    }
    report.admissible = true;
  }

  ByteReader reader_for(const BoxNode& node) const {
    const std::size_t offset =
        static_cast<std::size_t>(std::min<std::uint64_t>(node.payload_start,
                                                         size_));
    return ByteReader(data_ + offset, node.payload_size());
  }

  const BoxNode* find_top(std::uint32_t tag) const {
    for (const BoxNode& node : tree_.nodes) {
      if (node.parent == -1 && node.tag == tag) {
        return &node;
      }
    }
    return nullptr;
  }

  const BoxNode* find_child(const BoxNode& parent, std::uint32_t tag) const {
    for (int child_index : parent.children) {
      const BoxNode& child = tree_.nodes[static_cast<std::size_t>(child_index)];
      if (child.tag == tag) {
        return &child;
      }
    }
    return nullptr;
  }

  std::vector<const BoxNode*> find_children(const BoxNode& parent,
                                            std::uint32_t tag) const {
    std::vector<const BoxNode*> result;
    for (int child_index : parent.children) {
      const BoxNode& child = tree_.nodes[static_cast<std::size_t>(child_index)];
      if (child.tag == tag) {
        result.push_back(&child);
      }
    }
    return result;
  }

  void analyze_ftyp(Report& report) {
    const BoxNode* ftyp = find_top(make_tag('f', 't', 'y', 'p'));
    if (ftyp == nullptr) {
      add(report, DiagnosticCode::kFtypMissing, Severity::kError, "/",
          "missing top-level 'ftyp' box; cannot confirm HEIF/AVIF brand", 0, 0);
      return;
    }

    ByteReader reader = reader_for(*ftyp);
    const std::uint32_t major_brand = reader.u32();
    reader.u32(); // minor_version
    if (reader.failed() || ftyp->payload_size() < 8) {
      add(report, DiagnosticCode::kFtypTruncated, Severity::kError,
          ftyp->path, "ftyp payload is shorter than major_brand + minor_version",
          ftyp->payload_start, ftyp->payload_size());
      return;
    }

    bool known = is_known_brand(major_brand);
    while (reader.remaining() >= 4) {
      const std::uint32_t compatible = reader.u32();
      if (reader.failed()) {
        break;
      }
      if (is_known_brand(compatible)) {
        known = true;
      }
    }

    if (!known && limits_.warn_on_unknown_brand) {
      add(report, DiagnosticCode::kFtypBrandUnrecognized, Severity::kWarning,
          ftyp->path,
          "ftyp major/compatible brands do not include a recognized HEIF/AVIF "
          "brand (e.g. mif1, heic, avif); major brand is '" +
              tag_to_string(major_brand) + "'",
          ftyp->start, ftyp->header_size);
    }
  }

  void analyze_meta(Report& report, const BoxNode& meta) {
    if (meta.payload_size() < 4) {
      add(report, DiagnosticCode::kMetaFullBoxTruncated, Severity::kError,
          meta.path,
          "meta FullBox version/flags field is truncated",
          meta.payload_start, meta.payload_size());
      return;
    }

    const BoxNode* hdlr = find_child(meta, make_tag('h', 'd', 'l', 'r'));
    if (hdlr == nullptr) {
      add(report, DiagnosticCode::kHdlrMissing, Severity::kError, meta.path,
          "meta has no 'hdlr' handler box", meta.start, meta.header_size);
    } else {
      analyze_hdlr(report, *hdlr);
    }

    const BoxNode* pitm = find_child(meta, make_tag('p', 'i', 't', 'm'));
    if (pitm == nullptr) {
      add(report, DiagnosticCode::kPitmMissing, Severity::kError, meta.path,
          "meta has no 'pitm' primary item box; no main image is declared",
          meta.start, meta.header_size);
    } else {
      analyze_pitm(report, *pitm);
    }

    const BoxNode* iinf = find_child(meta, make_tag('i', 'i', 'n', 'f'));
    if (iinf == nullptr) {
      add(report, DiagnosticCode::kIinfMissing, Severity::kError, meta.path,
          "meta has no 'iinf' item information box", meta.start,
          meta.header_size);
    } else {
      analyze_iinf(report, *iinf);
    }

    const std::vector<const BoxNode*> ilocs =
        find_children(meta, make_tag('i', 'l', 'o', 'c'));
    if (ilocs.empty()) {
      add(report, DiagnosticCode::kIlocMissing, Severity::kError, meta.path,
          "meta has no 'iloc' item location table; item data cannot be located",
          meta.start, meta.header_size);
    } else {
      for (const BoxNode* iloc : ilocs) {
        analyze_iloc(report, meta, *iloc);
      }
    }

    for (const BoxNode* iref :
         find_children(meta, make_tag('i', 'r', 'e', 'f'))) {
      analyze_iref(report, *iref);
    }

    const BoxNode* iprp = find_child(meta, make_tag('i', 'p', 'r', 'p'));
    std::size_t property_count = 0;
    if (iprp == nullptr) {
      add(report, DiagnosticCode::kIprpMissing, Severity::kWarning, meta.path,
          "meta has no 'iprp' item properties container", meta.start,
          meta.header_size);
    } else {
      const BoxNode* ipco = find_child(*iprp, make_tag('i', 'p', 'c', 'o'));
      if (ipco == nullptr) {
        add(report, DiagnosticCode::kIprpMissing, Severity::kWarning,
            iprp->path, "iprp has no 'ipco' property container", iprp->start,
            iprp->header_size);
      } else {
        property_count = ipco->children.size();
      }
      for (const BoxNode* ipma :
           find_children(*iprp, make_tag('i', 'p', 'm', 'a'))) {
        analyze_ipma(report, *ipma, property_count);
      }
    }

    // Every ispe box declares pixel extents; check all of them (normally they
    // live inside ipco).
    for (const BoxNode& node : tree_.nodes) {
      if (node.tag == make_tag('i', 's', 'p', 'e')) {
        analyze_ispe(report, node);
      }
    }

    analyze_derivation_graph(report);
    analyze_grids(report);

    if (has_primary_ && item_index_.find(primary_id_) == item_index_.end()) {
      add(report, DiagnosticCode::kPitmItemNotFound, Severity::kError,
          "/meta/pitm[0]",
          "pitm declares primary item id " + std::to_string(primary_id_) +
              " but no 'infe' entry carries that item_id",
          0, 0, primary_id_);
    }
  }

  void analyze_hdlr(Report& report, const BoxNode& hdlr) {
    ByteReader reader = reader_for(hdlr);
    reader.u8(); // version
    reader.u24(); // flags
    reader.u32(); // pre_defined (must be 0)
    const std::uint32_t handler_type = reader.u32();
    if (reader.failed()) {
      add(report, DiagnosticCode::kHdlrTruncated, Severity::kError, hdlr.path,
          "hdlr payload is truncated before handler_type", hdlr.payload_start,
          hdlr.payload_size());
      return;
    }
    if (handler_type != make_tag('p', 'i', 'c', 't')) {
      add(report, DiagnosticCode::kHdlrHandlerNotPict, Severity::kError,
          hdlr.path,
          "hdlr handler_type is '" + tag_to_string(handler_type) +
              "'; image items require 'pict'",
          hdlr.payload_start + 8, 4);
    }
  }

  void analyze_pitm(Report& report, const BoxNode& pitm) {
    ByteReader reader = reader_for(pitm);
    const std::uint8_t version = reader.u8();
    reader.u24(); // flags
    const std::uint32_t item_id =
        (version == 1) ? reader.u32() : reader.u16();
    if (reader.failed()) {
      add(report, DiagnosticCode::kPitmTruncated, Severity::kError, pitm.path,
          "pitm item_ID field is truncated", pitm.payload_start,
          pitm.payload_size());
      return;
    }
    has_primary_ = true;
    primary_id_ = item_id;
  }

  void analyze_iinf(Report& report, const BoxNode& iinf) {
    ByteReader reader = reader_for(iinf);
    const std::uint8_t version = reader.u8();
    reader.u24(); // flags
    const std::uint32_t declared_count =
        (version == 1) ? reader.u32() : static_cast<std::uint32_t>(reader.u16());
    if (reader.failed()) {
      add(report, DiagnosticCode::kIinfTruncated, Severity::kError, iinf.path,
          "iinf entry_count field is truncated", iinf.payload_start,
          iinf.payload_size());
      return;
    }

    std::uint32_t infe_seen = 0;
    for (int child_index : iinf.children) {
      const BoxNode& infe = tree_.nodes[static_cast<std::size_t>(child_index)];
      if (infe.tag != make_tag('i', 'n', 'f', 'e')) {
        continue;
      }
      ++infe_seen;
      ByteReader entry = reader_for(infe);
      const std::uint8_t entry_version = entry.u8();
      entry.u24(); // flags
      const std::uint32_t item_id = entry.u16();
      entry.u16(); // item_protection_index
      std::uint32_t item_type = 0;
      if (entry_version == 2 || entry_version == 3) {
        item_type = entry.u32(); // item_type FourCC (hvc1/grid/iovl/iden/...)
      }
      if (entry.failed()) {
        add(report, DiagnosticCode::kInfeTruncated, Severity::kError,
            infe.path, "infe item entry is truncated", infe.payload_start,
            infe.payload_size());
        continue;
      }
      if (item_id == 0) {
        add(report, DiagnosticCode::kInfeTruncated, Severity::kError,
            infe.path, "infe carries item_id 0, which is invalid",
            infe.payload_start, 2);
        continue;
      }
      if (item_index_.find(item_id) != item_index_.end()) {
        add(report, DiagnosticCode::kDuplicateItemId, Severity::kError,
            infe.path, "duplicate item_id " + std::to_string(item_id) +
                           " declared by multiple infe entries",
            infe.payload_start + 4, 2, item_id);
        continue;
      }
      item_index_.emplace(item_id, items_.size());
      items_.push_back(ItemInfo{item_id, item_type, &infe});
    }

    if (declared_count != infe_seen) {
      add(report, DiagnosticCode::kIinfCountMismatch, Severity::kWarning,
          iinf.path,
          "iinf entry_count declares " + std::to_string(declared_count) +
              " but " + std::to_string(infe_seen) + " infe child boxes found",
          iinf.payload_start + 4, 2);
    }
  }

  static bool width_is_legal(std::uint8_t width) {
    return width == 0 || width == 4 || width == 8;
  }

  bool overlaps_meta_metadata(const BoxNode& meta, std::uint64_t start,
                             std::uint64_t end, std::string* hit_path) const {
    // The meta header plus its FullBox version/flags prefix is metadata.
    const std::uint64_t prefix_hi =
        std::min(meta.payload_start + 4, meta.usable_end);
    if (ranges_intersect(meta.start, prefix_hi, start, end)) {
      *hit_path = meta.path + " (meta header/FullBox)";
      return true;
    }
    // Every direct meta child except idat is metadata (hdlr/pitm/iinf/iloc/
    // iref/iprp ...). idat is payload storage and is allowed as an extent
    // target for construction_method=1.
    for (int child_index : meta.children) {
      const BoxNode& child =
          tree_.nodes[static_cast<std::size_t>(child_index)];
      if (child.tag == make_tag('i', 'd', 'a', 't')) {
        continue;
      }
      if (ranges_intersect(child.start, child.usable_end, start, end)) {
        *hit_path = child.path;
        return true;
      }
    }
    return false;
  }

  void analyze_iloc(Report& report, const BoxNode& meta,
                     const BoxNode& iloc) {
    ByteReader reader = reader_for(iloc);
    const std::uint8_t version = reader.u8();
    reader.u24(); // flags
    if (reader.failed()) {
      add(report, DiagnosticCode::kIlocTruncated, Severity::kError, iloc.path,
          "iloc FullBox header is truncated", iloc.payload_start,
          iloc.payload_size());
      return;
    }
    if (version > 2) {
      add(report, DiagnosticCode::kIlocVersionUnsupported, Severity::kError,
          iloc.path,
          "iloc version " + std::to_string(version) +
              " is not supported (detector implements versions 0/1/2)",
          iloc.payload_start, 1);
      return;
    }

    const std::uint8_t width_byte_0 = reader.u8();
    const std::uint8_t width_byte_1 = reader.u8();
    if (reader.failed()) {
      add(report, DiagnosticCode::kIlocTruncated, Severity::kError, iloc.path,
          "iloc width bytes are truncated", iloc.payload_start + 5, 2);
      return;
    }
    const std::uint8_t offset_size = (width_byte_0 >> 4) & 0x0Fu;
    const std::uint8_t length_size = width_byte_0 & 0x0Fu;
    const std::uint8_t base_offset_size = (width_byte_1 >> 4) & 0x0Fu;
    const std::uint8_t index_size = width_byte_1 & 0x0Fu;

    struct WidthField {
      const char* name;
      std::uint8_t width;
      std::uint64_t abs_offset;
    };
    const WidthField fields[] = {
        {"offset_size", offset_size, iloc.payload_start + 5},
        {"length_size", length_size, iloc.payload_start + 5},
        {"base_offset_size", base_offset_size, iloc.payload_start + 6},
        {"index_size", index_size, iloc.payload_start + 6},
    };
    bool width_error = false;
    for (const WidthField& field : fields) {
      if (!width_is_legal(field.width)) {
        width_error = true;
        add(report, DiagnosticCode::kIlocBadFieldWidth, Severity::kError,
            iloc.path,
            "iloc " + std::string(field.name) + "=" +
                std::to_string(field.width) +
                " is illegal; permitted widths are 0, 4 or 8",
            field.abs_offset, 1);
      }
    }
    if (width_error) {
      // Field widths drive every subsequent decode; do not guess alignment.
      return;
    }

    const std::uint32_t item_count =
        (version == 2) ? reader.u32()
                       : static_cast<std::uint32_t>(reader.u16());

    for (std::uint32_t item_index = 0; item_index < item_count; ++item_index) {
      if (reader.failed()) {
        add(report, DiagnosticCode::kIlocTruncated, Severity::kError, iloc.path,
            "iloc item table is truncated at item " +
                std::to_string(item_index),
            iloc.payload_start + reader.pos(), 0);
        return;
      }

      const std::uint32_t item_id =
          (version == 2) ? reader.u32() : reader.u16();
      std::uint16_t construction_method = 0;
      if (version == 1 || version == 2) {
        construction_method = reader.u16();
      }
      const std::uint64_t base_offset = reader.uint_field(base_offset_size);
      const std::uint16_t extent_count = reader.u16();
      if (reader.failed()) {
        add(report, DiagnosticCode::kIlocTruncated, Severity::kError,
            iloc.path + "#item=" + std::to_string(item_id),
            "iloc item header is truncated", iloc.payload_start + reader.pos(),
            0, item_id);
        return;
      }

      const std::string item_location =
          iloc.path + "#item=" + std::to_string(item_id);

      if (item_index_.find(item_id) == item_index_.end()) {
        add(report, DiagnosticCode::kIlocItemIdUnknown, Severity::kError,
            item_location,
            "iloc references item_id " + std::to_string(item_id) +
                " which has no matching infe entry",
            iloc.payload_start + reader.pos(), 0, item_id);
      }

      if (construction_method != 0 && construction_method != 1) {
        add(report, DiagnosticCode::kIlocUnknownConstructionMethod,
            Severity::kError, item_location,
            "iloc construction_method=" +
                std::to_string(construction_method) +
                " is outside the supported {0=file offset, 1=idat offset}",
            0, 2, item_id);
      }

      for (std::uint16_t extent_index = 0;
           extent_index < extent_count; ++extent_index) {
        if (version == 2 && index_size > 0) {
          reader.uint_field(index_size); // extent_index, not needed for checks
        }
        const std::uint64_t extent_offset = reader.uint_field(offset_size);
        const std::uint64_t extent_length = reader.uint_field(length_size);
        if (reader.failed()) {
          add(report, DiagnosticCode::kIlocTruncated, Severity::kError,
              item_location + "/extent=" + std::to_string(extent_index),
              "iloc extent fields are truncated",
              iloc.payload_start + reader.pos(), 0, item_id);
          return;
        }

        const std::string extent_location =
            item_location + "/extent=" + std::to_string(extent_index);

        std::uint64_t base_plus_offset = 0;
        const bool first_wrap =
            checked_add_u64(base_offset, extent_offset, base_plus_offset);
        std::uint64_t range_end = 0;
        const bool second_wrap =
            !first_wrap &&
            checked_add_u64(base_plus_offset, extent_length, range_end);
        if (first_wrap || second_wrap) {
          add(report, DiagnosticCode::kExtentOverflow, Severity::kError,
              extent_location,
              "extent arithmetic overflows uint64: base_offset=" +
                  std::to_string(base_offset) + " + extent_offset=" +
                  std::to_string(extent_offset) + " + extent_length=" +
                  std::to_string(extent_length),
              0, 0, item_id);
          continue;
        }
        const std::uint64_t range_start = base_plus_offset;

        if (construction_method == 0) {
          if (range_start > size_ || range_end > size_) {
            add(report, DiagnosticCode::kExtentOutOfFile, Severity::kError,
                extent_location,
                "file-offset extent [" + std::to_string(range_start) + ", " +
                    std::to_string(range_end) + ") is outside the file of " +
                    std::to_string(size_) + " bytes",
                range_start, extent_length, item_id);
            continue;
          }
          std::string overlap_path;
          if (overlaps_meta_metadata(meta, range_start, range_end,
                                     &overlap_path)) {
            add(report, DiagnosticCode::kExtentOverlapsMeta, Severity::kError,
                extent_location,
                "extent [" + std::to_string(range_start) + ", " +
                    std::to_string(range_end) +
                    ") overlaps meta metadata region " + overlap_path +
                    "; payload and metadata byte ranges must not alias",
                range_start, extent_length, item_id);
            continue;
          }
          locations_[item_id].push_back({range_start, range_end});
        } else if (construction_method == 1) {
          const BoxNode* idat =
              find_child(meta, make_tag('i', 'd', 'a', 't'));
          if (idat == nullptr) {
            add(report, DiagnosticCode::kIdatMissingForIdatMethod,
                Severity::kError, extent_location,
                "iloc construction_method=1 requires an 'idat' box inside meta",
                0, 0, item_id);
            continue;
          }
          std::uint64_t absolute_start = 0;
          const bool start_wrap =
              checked_add_u64(idat->payload_start, range_start, absolute_start);
          std::uint64_t absolute_end = 0;
          const bool end_wrap =
              !start_wrap &&
              checked_add_u64(absolute_start, extent_length, absolute_end);
          if (start_wrap || end_wrap) {
            add(report, DiagnosticCode::kExtentOverflow, Severity::kError,
                extent_location, "idat-relative extent arithmetic overflows",
                0, 0, item_id);
            continue;
          }
          if (absolute_start < idat->payload_start ||
              absolute_end > idat->usable_end || absolute_end > size_) {
            add(report, DiagnosticCode::kExtentOutOfIdat, Severity::kError,
                extent_location,
                "idat-relative extent resolves to [" +
                    std::to_string(absolute_start) + ", " +
                    std::to_string(absolute_end) + ") but idat payload spans [" +
                    std::to_string(idat->payload_start) + ", " +
                    std::to_string(idat->usable_end) + ")",
                absolute_start, extent_length, item_id);
            continue;
          }
          locations_[item_id].push_back({absolute_start, absolute_end});
        }
      }
    }
  }

  void analyze_iref(Report& report, const BoxNode& iref) {
    ByteReader reader = reader_for(iref);
    reader.u8(); // version
    reader.u24(); // flags
    if (reader.failed()) {
      add(report, DiagnosticCode::kIrefTruncated, Severity::kError, iref.path,
          "iref FullBox header is truncated", iref.payload_start,
          iref.payload_size());
      return;
    }

    for (int child_index : iref.children) {
      const BoxNode& reference =
          tree_.nodes[static_cast<std::size_t>(child_index)];
      const std::uint32_t reference_type = reference.tag;
      if (reference_type != make_tag('d', 'i', 'm', 'g') &&
          reference_type != make_tag('t', 'h', 'm', 'b') &&
          reference_type != make_tag('a', 'u', 'x', 'l')) {
        continue;
      }

      ByteReader ref_reader = reader_for(reference);
      const std::uint8_t ref_version = ref_reader.u8();
      ref_reader.u24(); // flags
      const std::uint32_t from_item =
          (ref_version == 1) ? ref_reader.u32() : ref_reader.u16();
      const std::uint16_t reference_count = ref_reader.u16();
      if (ref_reader.failed()) {
        add(report, DiagnosticCode::kIrefTruncated, Severity::kError,
            reference.path, "item reference box header is truncated",
            reference.payload_start, reference.payload_size());
        continue;
      }

      const std::string type_text = tag_to_string(reference_type);
      if (item_index_.find(from_item) == item_index_.end()) {
        add(report, DiagnosticCode::kIrefSourceMissing, Severity::kError,
            reference.path,
            type_text + " reference originates from unknown item_id " +
                std::to_string(from_item),
            reference.payload_start + 4, 2, from_item);
      }

      if (reference_type == make_tag('d', 'i', 'm', 'g')) {
        dimg_count_[from_item] =
            dimg_count_[from_item] + static_cast<std::uint32_t>(reference_count);
      }

      for (std::uint16_t i = 0; i < reference_count; ++i) {
        const std::uint32_t to_item =
            (ref_version == 1) ? ref_reader.u32() : ref_reader.u16();
        if (ref_reader.failed()) {
          add(report, DiagnosticCode::kIrefTruncated, Severity::kError,
              reference.path, "reference target list is truncated",
              reference.payload_start + ref_reader.pos(), 0, from_item);
          break;
        }
        if (item_index_.find(to_item) == item_index_.end()) {
          add(report, DiagnosticCode::kIrefTargetMissing, Severity::kError,
              reference.path + "#" + type_text + "[" + std::to_string(i) + "]",
              type_text + " reference from item " +
                  std::to_string(from_item) + " points to missing item_id " +
                  std::to_string(to_item),
              reference.payload_start + ref_reader.pos() -
                  (ref_version == 1 ? 4u : 2u),
              ref_version == 1 ? 4 : 2, to_item);
        }
        if (reference_type == make_tag('d', 'i', 'm', 'g')) {
          dimg_edges_[from_item].push_back(to_item);
        }
      }
    }
  }

  void analyze_derivation_graph(Report& report) {
    std::unordered_map<std::uint32_t, int> color;
    for (const auto& edge_list : dimg_edges_) {
      color.emplace(edge_list.first, 0);
      for (std::uint32_t target : edge_list.second) {
        color.emplace(target, 0);
      }
    }

    // Iterative DFS cycle detection (the detector must not recurse on an
    // adversarial graph any more than the decoder should).
    for (const auto& start_entry : color) {
      const std::uint32_t start = start_entry.first;
      if (color[start] != 0) {
        continue;
      }
      std::vector<std::uint32_t> stack_nodes;
      std::vector<std::size_t> stack_next;
      color[start] = 1;
      stack_nodes.push_back(start);
      stack_next.push_back(0);

      while (!stack_nodes.empty()) {
        const std::uint32_t u = stack_nodes.back();
        std::size_t& next_index = stack_next.back();
        const auto edges_it = dimg_edges_.find(u);
        if (edges_it != dimg_edges_.end() &&
            next_index < edges_it->second.size()) {
          const std::uint32_t v = edges_it->second[next_index++];
          const int v_color = color.count(v) ? color[v] : 0;
          if (v_color == 0) {
            color[v] = 1;
            stack_nodes.push_back(v);
            stack_next.push_back(0);
          } else if (v_color == 1) {
            if (u == v) {
              add(report, DiagnosticCode::kIrefSelfReference, Severity::kError,
                  "/meta/iref",
                  "derived image item " + std::to_string(u) +
                      " has a dimg reference to itself; decoding would recurse "
                      "forever",
                  0, 0, u);
            } else {
              std::string cycle_path = std::to_string(v);
              bool on_stack = false;
              for (std::size_t i = 0; i < stack_nodes.size(); ++i) {
                if (!on_stack) {
                  if (stack_nodes[i] == v) {
                    on_stack = true;
                  } else {
                    continue;
                  }
                }
                cycle_path += " -> " + std::to_string(stack_nodes[i]);
              }
              cycle_path += " -> " + std::to_string(v);
              add(report, DiagnosticCode::kIrefCycle, Severity::kError,
                  "/meta/iref",
                  "dimg derivation graph contains a directed cycle (" +
                      cycle_path + "); recursive decoding would not terminate",
                  0, 0, u);
            }
          }
        } else {
          color[u] = 2;
          stack_nodes.pop_back();
          stack_next.pop_back();
        }
      }
    }

    // Longest derivation chain (edge count) with iterative postorder DP.
    std::unordered_map<std::uint32_t, int> state;
    std::unordered_map<std::uint32_t, std::uint32_t> depth;
    std::uint32_t max_depth = 0;
    std::uint32_t deepest_item = 0;
    for (const auto& root_entry : color) {
      const std::uint32_t root = root_entry.first;
      if (state[root] == 2) {
        continue;
      }
      std::vector<std::uint32_t> path;
      std::vector<std::size_t> next_index;
      state[root] = 1;
      path.push_back(root);
      next_index.push_back(0);

      while (!path.empty()) {
        const std::uint32_t u = path.back();
        std::size_t& index = next_index.back();
        const auto edges_it = dimg_edges_.find(u);
        if (edges_it != dimg_edges_.end() &&
            index < edges_it->second.size()) {
          const std::uint32_t v = edges_it->second[index++];
          const int v_state = state.count(v) ? state[v] : 0;
          if (v_state == 0) {
            state[v] = 1;
            path.push_back(v);
            next_index.push_back(0);
          } else if (v_state == 2) {
            depth[u] = std::max(depth[u], depth[v] + 1);
          }
          // A node still on the stack is part of a cycle and is handled by the
          // cycle diagnostic above; it contributes no depth.
        } else {
          state[u] = 2;
          const std::uint32_t d = depth.count(u) ? depth[u] : 0;
          if (d > max_depth) {
            max_depth = d;
            deepest_item = u;
          }
          path.pop_back();
          next_index.pop_back();
          if (!path.empty()) {
            const std::uint32_t parent = path.back();
            depth[parent] = std::max(depth[parent], d + 1);
          }
        }
      }
    }

    if (max_depth > limits_.max_derivation_depth) {
      add(report, DiagnosticCode::kIrefDepthExceeded, Severity::kError,
          "/meta/iref",
          "dimg derivation nesting depth " + std::to_string(max_depth) +
              " starting at item " + std::to_string(deepest_item) +
              " exceeds the safe limit " +
              std::to_string(limits_.max_derivation_depth) +
              "; stack exhaustion risk in the decoder",
          0, 0, deepest_item);
    }
  }

  bool fetch_item_prefix(std::uint32_t item_id, std::size_t wanted,
                        std::vector<std::uint8_t>& output) const {
    const auto location_it = locations_.find(item_id);
    if (location_it == locations_.end()) {
      return false;
    }
    for (const ResolvedExtent& extent : location_it->second) {
      if (output.size() >= wanted) {
        break;
      }
      if (extent.end <= extent.start || extent.start >= size_) {
        continue;
      }
      const std::size_t available =
          static_cast<std::size_t>(std::min<std::uint64_t>(
              extent.end - extent.start, size_ - extent.start));
      const std::size_t take =
          std::min(wanted - output.size(), available);
      output.insert(output.end(), data_ + extent.start,
                    data_ + extent.start + take);
    }
    return output.size() >= wanted;
  }

  void analyze_grids(Report& report) {
    for (const ItemInfo& item : items_) {
      if (item.type != make_tag('g', 'r', 'i', 'd')) {
        continue;
      }
      std::uint32_t dimg_references = 0;
      const auto count_it = dimg_count_.find(item.id);
      if (count_it != dimg_count_.end()) {
        dimg_references = count_it->second;
      }

      std::vector<std::uint8_t> descriptor;
      const bool have_descriptor = fetch_item_prefix(item.id, 12, descriptor);
      const std::string item_location =
          "/meta/iinf/infe#item=" + std::to_string(item.id);
      if (!have_descriptor) {
        add(report, DiagnosticCode::kGridPayloadTruncated, Severity::kError,
            item_location,
            "grid item " + std::to_string(item.id) +
                " has fewer than 12 bytes for its Grid descriptor",
            0, 0, item.id);
        continue;
      }

      // Grid descriptor: version u8, flags u8, rows_minus_one u8,
      // columns_minus_one u8, output_width u32, output_height u32.
      const std::uint32_t rows = static_cast<std::uint32_t>(descriptor[2]) + 1;
      const std::uint32_t columns =
          static_cast<std::uint32_t>(descriptor[3]) + 1;
      const std::uint32_t output_width = read_u32_be(descriptor.data() + 4);
      const std::uint32_t output_height = read_u32_be(descriptor.data() + 8);
      const std::uint64_t declared_tiles =
          static_cast<std::uint64_t>(rows) * columns;

      if (declared_tiles != dimg_references) {
        add(report, DiagnosticCode::kGridTileCountMismatch, Severity::kError,
            item_location,
            "grid item " + std::to_string(item.id) + " declares " +
                std::to_string(rows) + " rows x " + std::to_string(columns) +
                " columns = " + std::to_string(declared_tiles) +
                " tiles but its dimg reference list contains " +
                std::to_string(dimg_references) + " source item(s)",
            0, 12, item.id);
      }

      if (output_width == 0 || output_height == 0) {
        add(report, DiagnosticCode::kGridDimensionsInvalid, Severity::kError,
            item_location,
            "grid item " + std::to_string(item.id) +
                " declares zero output dimension(s): " +
                std::to_string(output_width) + "x" +
                std::to_string(output_height),
            0, 8, item.id);
      }

      std::uint64_t pixel_count = 0;
      const bool overflow =
          checked_mul_u64(output_width, output_height, pixel_count);
      if (overflow || pixel_count > limits_.max_pixels_per_image) {
        add(report, DiagnosticCode::kGridPixelBudgetExceeded,
            Severity::kError, item_location,
            "grid item " + std::to_string(item.id) +
                " output dimensions " + std::to_string(output_width) + "x" +
                std::to_string(output_height) + " declare " +
                std::to_string(pixel_count) +
                " pixels, exceeding the safety budget of " +
                std::to_string(limits_.max_pixels_per_image) +
                " pixels (pixel allocation bomb)",
            0, 8, item.id);
      }
    }
  }

  void analyze_ispe(Report& report, const BoxNode& ispe) {
    ByteReader reader = reader_for(ispe);
    reader.u8(); // version
    reader.u24(); // flags
    const std::uint32_t width = reader.u32();
    const std::uint32_t height = reader.u32();
    if (reader.failed()) {
      add(report, DiagnosticCode::kIspeTruncated, Severity::kError, ispe.path,
          "ispe width/height fields are truncated", ispe.payload_start + 4, 8);
      return;
    }
    std::uint64_t pixel_count = 0;
    const bool overflow = checked_mul_u64(width, height, pixel_count);
    if (overflow || pixel_count > limits_.max_pixels_per_image) {
      add(report, DiagnosticCode::kIspePixelBudgetExceeded, Severity::kError,
          ispe.path,
          "ispe declares " + std::to_string(width) + "x" +
              std::to_string(height) + " = " + std::to_string(pixel_count) +
              " pixels, exceeding the safety budget of " +
              std::to_string(limits_.max_pixels_per_image) +
              " pixels (pixel allocation bomb)",
          ispe.payload_start + 4, 8);
    }
  }

  void analyze_ipma(Report& report, const BoxNode& ipma,
                    std::size_t property_count) {
    ByteReader reader = reader_for(ipma);
    const std::uint8_t version = reader.u8();
    reader.u24(); // flags
    const std::uint32_t entry_count = reader.u32();
    if (reader.failed()) {
      add(report, DiagnosticCode::kIpmaTruncated, Severity::kError, ipma.path,
          "ipma entry_count field is truncated", ipma.payload_start,
          ipma.payload_size());
      return;
    }

    for (std::uint32_t entry = 0; entry < entry_count; ++entry) {
      if (reader.failed()) {
        add(report, DiagnosticCode::kIpmaTruncated, Severity::kError, ipma.path,
            "ipma entry table truncated at entry " + std::to_string(entry),
            ipma.payload_start + reader.pos(), 0);
        return;
      }
      const std::uint32_t item_id =
          (version < 1) ? reader.u16() : reader.u32();
      const std::uint8_t association_count = reader.u8();
      for (std::uint8_t association = 0; association < association_count;
           ++association) {
        const std::uint64_t byte_absolute = ipma.payload_start + reader.pos();
        const std::uint8_t association_byte = reader.u8();
        if (reader.failed()) {
          add(report, DiagnosticCode::kIpmaTruncated, Severity::kError,
              ipma.path + "#entry=" + std::to_string(entry),
              "ipma property association byte is truncated",
              ipma.payload_start + reader.pos(), 0, item_id);
          return;
        }
        const std::uint32_t property_index =
            static_cast<std::uint32_t>(association_byte & 0x7Fu);
        const std::string location =
            ipma.path + "#entry=" + std::to_string(entry) + "/assoc=" +
            std::to_string(association);
        if (property_index == 0 ||
            property_index > static_cast<std::uint32_t>(property_count)) {
          add(report, DiagnosticCode::kIpmaPropertyIndexOutOfRange,
              Severity::kError, location,
              "ipma property_index " + std::to_string(property_index) +
                  " does not index any ipco entry (ipco has " +
                  std::to_string(property_count) +
                  " property/ies; indices are 1-based)",
              byte_absolute, 1, item_id);
        }
        if (item_index_.find(item_id) == item_index_.end()) {
          add(report, DiagnosticCode::kIpmaItemUnknown, Severity::kWarning,
              location,
              "ipma associates properties with unknown item_id " +
                  std::to_string(item_id),
              byte_absolute, 1, item_id);
        }
      }
    }
  }
};

} // namespace

Report analyze_buffer(const std::uint8_t* data, std::size_t size,
                      const Limits& limits) {
  Analyzer analyzer(data, size, limits);
  return analyzer.run();
}

} // namespace heif_guard::detail
