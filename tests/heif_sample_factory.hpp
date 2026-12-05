// Self-contained in-memory HEIF/AVIF sample factory for the unit tests and
// the fixture generator. Every sample is a real ISO BMFF byte layout built
// with explicit big-endian encoders; malicious samples differ from the valid
// baselines by exactly the attack under test (where practical).

#ifndef HEIF_GUARD_TEST_SAMPLE_FACTORY_HPP
#define HEIF_GUARD_TEST_SAMPLE_FACTORY_HPP

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace heif_guard_fixtures {

class Writer {
public:
  void u8(std::uint8_t value) { bytes_.push_back(value); }

  void u16(std::uint16_t value) {
    bytes_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }

  void u24(std::uint32_t value) {
    bytes_.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    bytes_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }

  void u32(std::uint32_t value) {
    bytes_.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    bytes_.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    bytes_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  }

  void u64(std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
  }

  // Encodes `value` in `width` big-endian bytes (test helper allows 1..8).
  void uint_n(std::uint64_t value, std::uint8_t width) {
    for (int i = static_cast<int>(width) - 1; i >= 0; --i) {
      bytes_.push_back(
          static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }
  }

  void tag(const char* fourcc) {
    for (int i = 0; i < 4; ++i) {
      bytes_.push_back(static_cast<std::uint8_t>(fourcc[i]));
    }
  }

  void append(const std::vector<std::uint8_t>& value) {
    bytes_.insert(bytes_.end(), value.begin(), value.end());
  }

  void cstr(const char* value) {
    while (*value != '\0') {
      bytes_.push_back(static_cast<std::uint8_t>(*value++));
    }
    bytes_.push_back(0);
  }

  std::size_t size() const { return bytes_.size(); }
  const std::vector<std::uint8_t>& data() const { return bytes_; }
  std::vector<std::uint8_t> take() { return std::move(bytes_); }

private:
  std::vector<std::uint8_t> bytes_;
};

inline std::vector<std::uint8_t> concat(
    const std::vector<std::vector<std::uint8_t>>& parts) {
  std::size_t total = 0;
  for (const auto& part : parts) {
    total += part.size();
  }
  std::vector<std::uint8_t> result;
  result.reserve(total);
  for (const auto& part : parts) {
    result.insert(result.end(), part.begin(), part.end());
  }
  return result;
}

// Normal box with an automatically computed 32-bit size.
inline std::vector<std::uint8_t> make_box(
    const char* type, const std::vector<std::uint8_t>& payload) {
  Writer writer;
  writer.u32(static_cast<std::uint32_t>(8 + payload.size()));
  writer.tag(type);
  writer.append(payload);
  return writer.take();
}

// FullBox: box header + version(1) + flags(3) + payload.
inline std::vector<std::uint8_t> make_fullbox(
    const char* type, std::uint8_t version, std::uint32_t flags,
    const std::vector<std::uint8_t>& payload) {
  Writer body;
  body.u8(version);
  body.u24(flags & 0xFFFFFFu);
  body.append(payload);
  return make_box(type, body.take());
}

// Box with an explicit size field (used to craft framing attacks). The body
// is everything after the 4-byte type field.
inline std::vector<std::uint8_t> make_raw_box(
    std::uint32_t size_field, const char* type,
    const std::vector<std::uint8_t>& body) {
  Writer writer;
  writer.u32(size_field);
  writer.tag(type);
  writer.append(body);
  return writer.take();
}

inline std::vector<std::uint8_t> make_ftyp(
    const char* major_brand = "mif1",
    const std::vector<std::string>& compatible = {"mif1", "heic"}) {
  Writer payload;
  payload.tag(major_brand);
  payload.u32(0); // minor_version
  for (const std::string& brand : compatible) {
    payload.tag(brand.c_str());
  }
  return make_box("ftyp", payload.take());
}

inline std::vector<std::uint8_t> make_hdlr(
    const char* handler_type = "pict", const char* name = "heif-guard") {
  Writer payload;
  payload.u32(0); // pre_defined
  payload.tag(handler_type);
  for (int i = 0; i < 3; ++i) {
    payload.u32(0); // reserved
  }
  payload.cstr(name);
  return make_fullbox("hdlr", 0, 0, payload.take());
}

inline std::vector<std::uint8_t> make_pitm(std::uint32_t item_id,
                                          std::uint8_t version = 0) {
  Writer payload;
  if (version == 1) {
    payload.u32(item_id);
  } else {
    payload.u16(static_cast<std::uint16_t>(item_id));
  }
  return make_fullbox("pitm", version, 0, payload.take());
}

inline std::vector<std::uint8_t> make_infe(std::uint32_t item_id,
                                          const std::string& item_type,
                                          const std::string& name = "") {
  Writer payload;
  payload.u16(static_cast<std::uint16_t>(item_id));
  payload.u16(0); // item_protection_index
  payload.tag(item_type.c_str());
  payload.cstr(name.c_str());
  return make_fullbox("infe", 2, 0, payload.take());
}

inline std::vector<std::uint8_t> make_iinf(
    const std::vector<std::pair<std::uint32_t, std::string>>& items) {
  Writer payload;
  payload.u16(static_cast<std::uint16_t>(items.size()));
  for (const auto& item : items) {
    payload.append(make_infe(item.first, item.second));
  }
  return make_fullbox("iinf", 0, 0, payload.take());
}

inline std::vector<std::uint8_t> make_ispe(std::uint32_t width,
                                          std::uint32_t height) {
  Writer payload;
  payload.u32(width);
  payload.u32(height);
  return make_fullbox("ispe", 0, 0, payload.take());
}

inline std::vector<std::uint8_t> dummy_hvcc() {
  return std::vector<std::uint8_t>{0x01, 0x01, 0x60, 0x00, 0x00,
                                    0x00, 0x00, 0x00, 0x00, 0x01};
}

struct IlocExtentSpec {
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
  std::uint64_t index = 0;
};

struct IlocItemSpec {
  std::uint32_t item_id = 0;
  std::uint16_t construction_method = 0;
  std::uint64_t base_offset = 0;
  std::vector<IlocExtentSpec> extents;
};

struct IlocSpec {
  std::uint8_t version = 0;
  std::uint8_t offset_size = 4;
  std::uint8_t length_size = 4;
  std::uint8_t base_offset_size = 4;
  std::uint8_t index_size = 0;
  std::vector<IlocItemSpec> items;
};

inline std::vector<std::uint8_t> make_iloc(const IlocSpec& spec) {
  Writer writer;
  writer.u8(spec.version);
  writer.u24(0); // flags
  writer.u8(static_cast<std::uint8_t>((spec.offset_size << 4) |
                                     (spec.length_size & 0x0Fu)));
  writer.u8(static_cast<std::uint8_t>((spec.base_offset_size << 4) |
                                     (spec.index_size & 0x0Fu)));
  if (spec.version == 2) {
    writer.u32(static_cast<std::uint32_t>(spec.items.size()));
  } else {
    writer.u16(static_cast<std::uint16_t>(spec.items.size()));
  }
  for (const IlocItemSpec& item : spec.items) {
    if (spec.version == 2) {
      writer.u32(item.item_id);
    } else {
      writer.u16(static_cast<std::uint16_t>(item.item_id));
    }
    if (spec.version == 1 || spec.version == 2) {
      writer.u16(item.construction_method);
    }
    writer.uint_n(item.base_offset, spec.base_offset_size);
    writer.u16(static_cast<std::uint16_t>(item.extents.size()));
    for (const IlocExtentSpec& extent : item.extents) {
      if (spec.version == 2 && spec.index_size > 0) {
        writer.uint_n(extent.index, spec.index_size);
      }
      writer.uint_n(extent.offset, spec.offset_size);
      writer.uint_n(extent.length, spec.length_size);
    }
  }
  return make_box("iloc", writer.take());
}

struct IpmaEntrySpec {
  std::uint32_t item_id = 0;
  std::vector<std::uint8_t> associations; // raw property-index bytes
};

inline std::vector<std::uint8_t> make_ipma(
    std::uint8_t version, const std::vector<IpmaEntrySpec>& entries) {
  Writer writer;
  writer.u8(version);
  writer.u24(0);
  writer.u32(static_cast<std::uint32_t>(entries.size()));
  for (const IpmaEntrySpec& entry : entries) {
    if (version < 1) {
      writer.u16(static_cast<std::uint16_t>(entry.item_id));
    } else {
      writer.u32(entry.item_id);
    }
    writer.u8(static_cast<std::uint8_t>(entry.associations.size()));
    writer.append(entry.associations);
  }
  return make_box("ipma", writer.take());
}

struct ReferenceSpec {
  std::string type; // "dimg", "thmb" or "auxl"
  std::uint32_t from_item = 0;
  std::vector<std::uint32_t> to_items;
  std::uint8_t version = 0;
};

inline std::vector<std::uint8_t> make_iref(
    const std::vector<ReferenceSpec>& references) {
  Writer payload;
  for (const ReferenceSpec& reference : references) {
    Writer box_payload;
    box_payload.u8(reference.version);
    box_payload.u24(0);
    if (reference.version == 1) {
      box_payload.u32(reference.from_item);
    } else {
      box_payload.u16(static_cast<std::uint16_t>(reference.from_item));
    }
    box_payload.u16(static_cast<std::uint16_t>(reference.to_items.size()));
    for (std::uint32_t to_item : reference.to_items) {
      if (reference.version == 1) {
        box_payload.u32(to_item);
      } else {
        box_payload.u16(static_cast<std::uint16_t>(to_item));
      }
    }
    payload.append(make_box(reference.type.c_str(), box_payload.take()));
  }
  return make_fullbox("iref", 0, 0, payload.take());
}

inline std::vector<std::uint8_t> grid_descriptor(std::uint8_t rows_minus_one,
                                                std::uint8_t columns_minus_one,
                                                std::uint32_t output_width,
                                                std::uint32_t output_height) {
  Writer writer;
  writer.u8(0); // grid version
  writer.u8(0); // flags
  writer.u8(rows_minus_one);
  writer.u8(columns_minus_one);
  writer.u32(output_width);
  writer.u32(output_height);
  return writer.take();
}

inline std::vector<std::uint8_t> tile_payload(std::uint8_t seed) {
  std::vector<std::uint8_t> payload(24);
  payload[0] = 0x00;
  payload[1] = 0x00;
  payload[2] = 0x00;
  payload[3] = 0x01; // fake HEVC NAL start code
  payload[4] = 0x67;
  payload[5] = seed;
  for (std::size_t i = 6; i < payload.size(); ++i) {
    payload[i] = static_cast<std::uint8_t>(seed + static_cast<int>(i) * 7);
  }
  return payload;
}

struct BlobHandle {
  std::size_t offset = 0;
  std::size_t length = 0;
};

// Accumulates payload bytes for one mdat/idat box.
class PayloadBank {
public:
  BlobHandle add(const std::vector<std::uint8_t>& data) {
    BlobHandle handle{body_.size(), data.size()};
    body_.insert(body_.end(), data.begin(), data.end());
    return handle;
  }

  const std::vector<std::uint8_t>& bytes() const { return body_; }

private:
  std::vector<std::uint8_t> body_;
};

// Assembles the common top-level layout ftyp + mdat + meta. Because mdat is
// the second box and uses the normal 32-bit size form, its payload starts at
// ftyp.size() + 8; iloc file offsets can therefore be computed before the
// meta children are serialized.
struct MdatStage {
  std::vector<std::uint8_t> ftyp = make_ftyp();
  PayloadBank bank;

  std::uint64_t mdat_payload_absolute() const {
    return static_cast<std::uint64_t>(ftyp.size()) + 8;
  }

  std::vector<std::uint8_t> finish(
      const std::vector<std::uint8_t>& meta_children) const {
    std::vector<std::uint8_t> output = ftyp;
    const std::vector<std::uint8_t> mdat = make_box("mdat", bank.bytes());
    output.insert(output.end(), mdat.begin(), mdat.end());
    const std::vector<std::uint8_t> meta =
        make_fullbox("meta", 0, 0, meta_children);
    output.insert(output.end(), meta.begin(), meta.end());
    return output;
  }
};

inline std::vector<std::uint8_t> make_iprp_for_item(
    std::uint32_t item_id, std::uint32_t ispe_width = 64,
    std::uint32_t ispe_height = 64,
    const std::vector<std::uint8_t>& associations = {0x81, 0x02},
    std::size_t property_count_override = 0) {
  const std::vector<std::uint8_t> ispe = make_ispe(ispe_width, ispe_height);
  const std::vector<std::uint8_t> hvcc = make_box("hvcC", dummy_hvcc());
  const std::vector<std::uint8_t> ipco = make_box("ipco", concat({ispe, hvcc}));
  const std::vector<IpmaEntrySpec> entries = {{item_id, associations}};
  const std::vector<std::uint8_t> ipma = make_ipma(0, entries);
  (void)property_count_override;
  return make_box("iprp", concat({ipco, ipma}));
}

struct SingleMetaOptions {
  std::uint32_t pitm_item_id = 1;
  bool include_pitm = true;
  std::uint8_t iloc_version = 0;
  std::uint8_t offset_size = 4;
  std::uint8_t length_size = 4;
  std::uint8_t base_offset_size = 4;
  std::uint16_t construction_method = 0;
  std::uint64_t extent_offset = 0; // 0 => use the mdat tile absolute offset
  std::uint64_t extent_length = 0;  // 0 => use the tile payload length
  bool extent_offset_is_max = false;
  std::uint32_t ispe_width = 64;
  std::uint32_t ispe_height = 64;
  std::vector<std::uint8_t> ipma_associations = {0x81, 0x02};
  bool include_ipma = true;
  std::vector<std::vector<std::uint8_t>> extra_meta_children;
};

// Builds the standard single-image meta child sequence. `tile_absolute` is
// the absolute file offset of the tile payload in the surrounding mdat.
inline std::vector<std::uint8_t> build_single_meta_children(
    std::uint64_t tile_absolute, std::uint64_t tile_length,
    const SingleMetaOptions& options) {
  std::vector<std::vector<std::uint8_t>> parts;
  parts.push_back(make_hdlr());
  if (options.include_pitm) {
    parts.push_back(make_pitm(options.pitm_item_id));
  }
  parts.push_back(make_iinf({{1, "hvc1"}}));

  IlocSpec iloc;
  iloc.version = options.iloc_version;
  iloc.offset_size = options.offset_size;
  iloc.length_size = options.length_size;
  iloc.base_offset_size = options.base_offset_size;
  IlocItemSpec item;
  item.item_id = 1;
  item.construction_method = options.construction_method;
  if (options.extent_offset_is_max) {
    item.extents.push_back(
        {std::numeric_limits<std::uint64_t>::max(), tile_length});
  } else if (options.extent_offset != 0) {
    item.extents.push_back(
        {options.extent_offset,
         options.extent_length != 0 ? options.extent_length : tile_length});
  } else {
    item.extents.push_back(
        {tile_absolute, options.extent_length != 0 ? options.extent_length
                                                 : tile_length});
  }
  iloc.items.push_back(item);
  parts.push_back(make_iloc(iloc));

  const std::vector<std::uint8_t> ispe =
      make_ispe(options.ispe_width, options.ispe_height);
  const std::vector<std::uint8_t> hvcc = make_box("hvcC", dummy_hvcc());
  const std::vector<std::uint8_t> ipco =
      make_box("ipco", concat({ispe, hvcc}));
  if (options.include_ipma) {
    const std::vector<IpmaEntrySpec> entries = {
        {1, options.ipma_associations}};
    const std::vector<std::uint8_t> ipma = make_ipma(0, entries);
    parts.push_back(make_box("iprp", concat({ipco, ipma})));
  } else {
    parts.push_back(make_box("iprp", ipco));
  }
  for (const auto& extra : options.extra_meta_children) {
    parts.push_back(extra);
  }
  return concat(parts);
}

// ---------------------------------------------------------------------------
// Valid baselines (must be admitted with zero diagnostics).
// ---------------------------------------------------------------------------

inline std::vector<std::uint8_t> valid_single() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  const std::uint64_t tile_abs =
      stage.mdat_payload_absolute() + tile.offset;
  const SingleMetaOptions options;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(tile_abs, tile.length, options);
  return stage.finish(children);
}

struct GridScenarioOptions {
  std::uint8_t rows_minus_one = 1; // => 2 rows
  std::uint8_t columns_minus_one = 1; // => 2 columns
  std::uint32_t output_width = 256;
  std::uint32_t output_height = 256;
  std::vector<std::uint32_t> dimg_targets = {1, 2, 3, 4};
  bool add_bad_thmb = false;
};

inline std::vector<std::uint8_t> make_grid_scenario(
    const GridScenarioOptions& options) {
  MdatStage stage;
  const BlobHandle grid_blob =
      stage.bank.add(grid_descriptor(options.rows_minus_one,
                                     options.columns_minus_one,
                                     options.output_width,
                                     options.output_height));
  const std::uint64_t grid_abs =
      stage.mdat_payload_absolute() + grid_blob.offset;

  std::vector<BlobHandle> tiles;
  for (std::size_t i = 0; i < 4; ++i) {
    tiles.push_back(stage.bank.add(tile_payload(static_cast<std::uint8_t>(i + 1))));
  }

  IlocSpec iloc;
  IlocItemSpec grid_item;
  grid_item.item_id = 10;
  grid_item.extents.push_back({grid_abs, grid_blob.length});
  iloc.items.push_back(grid_item);
  for (std::size_t i = 0; i < 4; ++i) {
    IlocItemSpec tile_item;
    tile_item.item_id = static_cast<std::uint32_t>(i + 1);
    tile_item.extents.push_back(
        {stage.mdat_payload_absolute() + tiles[i].offset, tiles[i].length});
    iloc.items.push_back(tile_item);
  }

  const std::vector<std::uint8_t> iinf = make_iinf(
      {{1, "hvc1"}, {2, "hvc1"}, {3, "hvc1"}, {4, "hvc1"}, {10, "grid"}});

  std::vector<ReferenceSpec> references;
  references.push_back({"dimg", 10, options.dimg_targets});
  if (options.add_bad_thmb) {
    references.push_back({"thmb", 10, {77}});
  }
  const std::vector<std::uint8_t> iref = make_iref(references);

  const std::vector<std::uint8_t> ipco = make_box(
      "ipco", concat({make_ispe(256, 256), make_ispe(64, 64),
                      make_box("hvcC", dummy_hvcc())}));
  std::vector<IpmaEntrySpec> ipma_entries;
  ipma_entries.push_back({10, {0x81}}); // essential property index 1 = grid ispe
  for (std::uint32_t id = 1; id <= 4; ++id) {
    ipma_entries.push_back({id, {0x82}}); // essential property index 2 = tile ispe
  }
  const std::vector<std::uint8_t> ipma = make_ipma(0, ipma_entries);
  const std::vector<std::uint8_t> iprp =
      make_box("iprp", concat({ipco, ipma}));

  const std::vector<std::uint8_t> children = concat(
      {make_hdlr(), make_pitm(10), iinf, make_iloc(iloc), iref, iprp});
  return stage.finish(children);
}

inline std::vector<std::uint8_t> valid_grid_2x2() {
  return make_grid_scenario(GridScenarioOptions{});
}

// Happy-path exercise of iloc version 1 + construction_method=1 (idat).
inline std::vector<std::uint8_t> valid_single_idat_method1() {
  const std::vector<std::uint8_t> ftyp = make_ftyp();
  PayloadBank bank;
  const BlobHandle tile = bank.add(tile_payload(7));
  const std::vector<std::uint8_t> idat = make_box("idat", bank.bytes());

  IlocSpec iloc;
  iloc.version = 1;
  IlocItemSpec item;
  item.item_id = 1;
  item.construction_method = 1;
  item.extents.push_back({tile.offset, tile.length});
  iloc.items.push_back(item);

  const std::vector<std::uint8_t> children = concat(
      {make_hdlr(), make_pitm(1), make_iinf({{1, "hvc1"}}),
       make_iloc(iloc), make_iprp_for_item(1, 64, 64), idat});
  return concat({ftyp, make_fullbox("meta", 0, 0, children)});
}

// ---------------------------------------------------------------------------
// Framing attacks (invariant 1).
// ---------------------------------------------------------------------------

inline std::vector<std::uint8_t> mal_box_size_too_small() {
  std::vector<std::uint8_t> sample = valid_single();
  const std::vector<std::uint8_t> bad = make_raw_box(6, "zzzz", {});
  sample.insert(sample.end(), bad.begin(), bad.end());
  return sample;
}

inline std::vector<std::uint8_t> mal_box_end_beyond_file() {
  std::vector<std::uint8_t> sample = valid_single();
  const std::vector<std::uint8_t> bad = make_raw_box(1000, "zzzz", {});
  sample.insert(sample.end(), bad.begin(), bad.end());
  return sample;
}

inline std::vector<std::uint8_t> mal_large_size_wrap() {
  std::vector<std::uint8_t> sample = valid_single();
  const std::uint64_t start = static_cast<std::uint64_t>(sample.size());
  // start + largesize wraps mod 2^64 to zero.
  const std::uint64_t largesize =
      std::numeric_limits<std::uint64_t>::max() - start + 1;
  Writer writer;
  writer.u32(1); // size == 1 => largesize follows
  writer.tag("lrg!");
  writer.u64(largesize);
  const std::vector<std::uint8_t> bad = writer.take();
  sample.insert(sample.end(), bad.begin(), bad.end());
  return sample;
}

inline std::vector<std::uint8_t> mal_child_out_of_parent() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  const std::uint64_t tile_abs =
      stage.mdat_payload_absolute() + tile.offset;
  SingleMetaOptions options;
  options.extra_meta_children.push_back(make_raw_box(120, "zzzz", {}));
  const std::vector<std::uint8_t> children =
      build_single_meta_children(tile_abs, tile.length, options);
  return stage.finish(children);
}

// ---------------------------------------------------------------------------
// iloc attacks (invariant 2).
// ---------------------------------------------------------------------------

inline std::vector<std::uint8_t> mal_iloc_bad_field_width() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  SingleMetaOptions options;
  options.offset_size = 2; // illegal: only 0/4/8 accepted
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

inline std::vector<std::uint8_t> mal_iloc_extent_overflow() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  SingleMetaOptions options;
  options.offset_size = 8;
  options.length_size = 8;
  options.base_offset_size = 8;
  options.extent_offset_is_max = true;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

inline std::vector<std::uint8_t> mal_iloc_out_of_file() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  SingleMetaOptions options;
  options.extent_offset = 0xFFFFF000u; // ~4 GiB, far past this small file
  options.extent_length = 16;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

inline std::vector<std::uint8_t> mal_iloc_overlaps_meta() {
  const std::vector<std::uint8_t> ftyp = make_ftyp();
  SingleMetaOptions options;
  // meta is the box immediately after ftyp; point the extent at meta's own
  // header (absolute offset == ftyp size).
  options.extent_offset = ftyp.size();
  options.extent_length = 16;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(0, 0, options);
  const std::vector<std::uint8_t> meta =
      make_fullbox("meta", 0, 0, children);
  return concat({ftyp, meta});
}

inline std::vector<std::uint8_t> mal_iloc_idat_out_of_bounds() {
  const std::vector<std::uint8_t> ftyp = make_ftyp();
  PayloadBank bank;
  bank.add(std::vector<std::uint8_t>{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
                                     0x00, 0x11}); // idat payload = 8 bytes
  const std::vector<std::uint8_t> idat = make_box("idat", bank.bytes());

  IlocSpec iloc;
  iloc.version = 1;
  IlocItemSpec item;
  item.item_id = 1;
  item.construction_method = 1;
  item.extents.push_back({0, 100}); // claims 100 bytes inside an 8-byte idat
  iloc.items.push_back(item);

  const std::vector<std::uint8_t> children = concat(
      {make_hdlr(), make_pitm(1), make_iinf({{1, "hvc1"}}),
       make_iloc(iloc), make_iprp_for_item(1, 64, 64), idat});
  return concat({ftyp, make_fullbox("meta", 0, 0, children)});
}

// ---------------------------------------------------------------------------
// iref graph attacks (invariant 3).
// ---------------------------------------------------------------------------

inline std::vector<std::uint8_t> mal_iref_missing_target() {
  GridScenarioOptions options;
  options.dimg_targets = {1, 2, 3, 99}; // 99 does not exist
  options.add_bad_thmb = true;           // thmb 10 -> 77 also missing
  return make_grid_scenario(options);
}

inline std::vector<std::uint8_t> mal_iref_self_reference() {
  MdatStage stage;
  const BlobHandle descriptor =
      stage.bank.add(grid_descriptor(0, 0, 16, 16)); // 1x1 grid
  IlocSpec iloc;
  IlocItemSpec item;
  item.item_id = 10;
  item.extents.push_back(
      {stage.mdat_payload_absolute() + descriptor.offset, descriptor.length});
  iloc.items.push_back(item);
  const std::vector<std::uint8_t> ipco =
      make_box("ipco", concat({make_ispe(16, 16), make_box("hvcC", dummy_hvcc())}));
  const std::vector<std::uint8_t> ipma =
      make_ipma(0, {{10, {0x81}}});
  const std::vector<std::uint8_t> iprp =
      make_box("iprp", concat({ipco, ipma}));
  const std::vector<std::uint8_t> children = concat(
      {make_hdlr(), make_pitm(10), make_iinf({{10, "grid"}}),
       make_iloc(iloc), make_iref({{"dimg", 10, {10}}}), iprp});
  return stage.finish(children);
}

inline std::vector<std::uint8_t> mal_iref_cycle() {
  MdatStage stage;
  const BlobHandle desc_a =
      stage.bank.add(grid_descriptor(0, 0, 16, 16));
  const BlobHandle desc_b =
      stage.bank.add(grid_descriptor(0, 0, 16, 16));
  IlocSpec iloc;
  IlocItemSpec item_a;
  item_a.item_id = 10;
  item_a.extents.push_back(
      {stage.mdat_payload_absolute() + desc_a.offset, desc_a.length});
  IlocItemSpec item_b;
  item_b.item_id = 11;
  item_b.extents.push_back(
      {stage.mdat_payload_absolute() + desc_b.offset, desc_b.length});
  iloc.items.push_back(item_a);
  iloc.items.push_back(item_b);
  const std::vector<std::uint8_t> ipco =
      make_box("ipco", concat({make_ispe(16, 16), make_box("hvcC", dummy_hvcc())}));
  const std::vector<std::uint8_t> ipma =
      make_ipma(0, {{10, {0x81}}, {11, {0x81}}});
  const std::vector<std::uint8_t> iprp =
      make_box("iprp", concat({ipco, ipma}));
  const std::vector<std::uint8_t> children = concat(
      {make_hdlr(), make_pitm(10), make_iinf({{10, "grid"}, {11, "grid"}}),
       make_iloc(iloc),
       make_iref({{"dimg", 10, {11}}, {"dimg", 11, {10}}}), iprp});
  return stage.finish(children);
}

// 20-deep grid chain (safe default cap is 8); every grid is a consistent 1x1
// descriptor so depth is the only violated invariant.
inline std::vector<std::uint8_t> mal_iref_depth() {
  MdatStage stage;
  IlocSpec iloc;
  std::vector<std::pair<std::uint32_t, std::string>> infe_items;
  std::vector<IpmaEntrySpec> ipma_entries;
  for (int i = 0; i < 20; ++i) {
    const std::uint32_t id = static_cast<std::uint32_t>(100 + i);
    const BlobHandle descriptor =
        stage.bank.add(grid_descriptor(0, 0, 16, 16));
    IlocItemSpec item;
    item.item_id = id;
    item.extents.push_back(
        {stage.mdat_payload_absolute() + descriptor.offset, descriptor.length});
    iloc.items.push_back(item);
    infe_items.push_back({id, "grid"});
    ipma_entries.push_back({id, {0x81}});
  }
  const BlobHandle leaf_tile = stage.bank.add(tile_payload(9));
  const std::uint32_t leaf_id = 200;
  IlocItemSpec leaf_item;
  leaf_item.item_id = leaf_id;
  leaf_item.extents.push_back(
      {stage.mdat_payload_absolute() + leaf_tile.offset, leaf_tile.length});
  iloc.items.push_back(leaf_item);
  infe_items.push_back({leaf_id, "hvc1"});
  ipma_entries.push_back({leaf_id, {0x81}});

  std::vector<ReferenceSpec> references;
  for (int i = 0; i < 19; ++i) {
    references.push_back(
        {"dimg", static_cast<std::uint32_t>(100 + i),
         {static_cast<std::uint32_t>(101 + i)}});
  }
  references.push_back({"dimg", 119, {200}});

  const std::vector<std::uint8_t> ipco =
      make_box("ipco", concat({make_ispe(16, 16), make_box("hvcC", dummy_hvcc())}));
  const std::vector<std::uint8_t> ipma = make_ipma(0, ipma_entries);
  const std::vector<std::uint8_t> iprp =
      make_box("iprp", concat({ipco, ipma}));
  const std::vector<std::uint8_t> children = concat(
      {make_hdlr(), make_pitm(100), make_iinf(infe_items), make_iloc(iloc),
       make_iref(references), iprp});
  return stage.finish(children);
}

// ---------------------------------------------------------------------------
// Grid / pixel bomb attacks (invariant 4).
// ---------------------------------------------------------------------------

inline std::vector<std::uint8_t> mal_grid_tile_count_mismatch() {
  GridScenarioOptions options;
  options.rows_minus_one = 2; // rows = 3
  options.columns_minus_one = 1; // columns = 2 => 6 tiles vs 4 dimg refs
  return make_grid_scenario(options);
}

inline std::vector<std::uint8_t> mal_grid_pixel_bomb() {
  GridScenarioOptions options;
  options.output_width = 70000;  // 70000 * 70000 = 4.9e9 pixels
  options.output_height = 70000;
  return make_grid_scenario(options);
}

inline std::vector<std::uint8_t> mal_ispe_pixel_bomb() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  SingleMetaOptions options;
  options.ispe_width = 200000; // 4e10 pixels
  options.ispe_height = 200000;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

// ---------------------------------------------------------------------------
// ipma / pitm attacks (invariant 5).
// ---------------------------------------------------------------------------

// `association_byte` encodes (essential<<7)|property_index; e.g. 0x85 is
// essential + index 5, while 0x00 is index 0.
inline std::vector<std::uint8_t> mal_ipma_index_out_of_range(
    std::uint8_t association_byte = 0x85) {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  SingleMetaOptions options;
  options.ipma_associations = {association_byte};
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

inline std::vector<std::uint8_t> mal_pitm_missing() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  SingleMetaOptions options;
  options.include_pitm = false;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

inline std::vector<std::uint8_t> mal_pitm_id_not_found() {
  MdatStage stage;
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  SingleMetaOptions options;
  options.pitm_item_id = 777;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

// Non-HEIF brand ftyp (warning path; still structurally admissible).
inline std::vector<std::uint8_t> sample_unknown_brand() {
  MdatStage stage;
  stage.ftyp = make_ftyp("xxxx", {"yyyy"});
  const BlobHandle tile = stage.bank.add(tile_payload(1));
  const SingleMetaOptions options;
  const std::vector<std::uint8_t> children =
      build_single_meta_children(stage.mdat_payload_absolute() + tile.offset,
                                tile.length, options);
  return stage.finish(children);
}

} // namespace heif_guard_fixtures

#endif // HEIF_GUARD_TEST_SAMPLE_FACTORY_HPP
