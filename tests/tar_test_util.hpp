#pragma once

// Test-only utilities: deterministic TAR archive builder, trace collecting
// handler and chunking-strategy differential runner. Zero external deps.

#include "tar_stream/tar_stream.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tsu {

using namespace tarstream;

// ---------------------------------------------------------------------------
// Deterministic archive writer (enough to craft valid and malformed fixtures)
// ---------------------------------------------------------------------------

inline std::vector<std::uint8_t> encodeBase256(std::uint64_t value, std::size_t length) {
    std::vector<std::uint8_t> field(length, 0);
    for (std::size_t i = length - 1; i >= 1; --i) {
        field[i] = static_cast<std::uint8_t>(value & 0xFFu);
        value >>= 8;
    }
    field[0] = static_cast<std::uint8_t>(0x80u | (value & 0x7Fu));
    return field;
}

struct HeaderSpec {
    std::string name;
    std::string linkname;
    unsigned typeflag = static_cast<unsigned>('0');
    std::uint32_t mode = 0644;
    std::uint64_t uid = 0;
    std::uint64_t gid = 0;
    std::uint64_t size = 0;
    std::uint64_t mtime = 0;
    std::uint64_t devmajor = 0;
    std::uint64_t devminor = 0;
    std::string uname;
    std::string gname;
    std::string prefix;
    std::string magic = "ustar";
    bool base256_size = false;
    bool base256_mtime = false;
    bool signed_checksum = false;  // compute the stored checksum with signed char sums
    bool corrupt_checksum = false;
    std::uint8_t type_override = 0;  // if non-zero, raw typeflag byte
};

class TarWriter {
public:
    void appendRaw(const void* data, std::size_t length) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        out_.insert(out_.end(), bytes, bytes + length);
    }

    void appendBlock(const std::uint8_t block[BLOCK_SIZE]) {
        out_.insert(out_.end(), block, block + BLOCK_SIZE);
    }

    void addZeroBlocks(int count = 2) {
        out_.insert(out_.end(), static_cast<std::size_t>(count) * BLOCK_SIZE, 0);
    }

    void addPayload(const std::string& payload, bool pad_to_block = true) {
        appendRaw(payload.data(), payload.size());
        if (pad_to_block) {
            std::size_t remainder = payload.size() % BLOCK_SIZE;
            if (remainder != 0)
                out_.insert(out_.end(), BLOCK_SIZE - remainder, 0);
        }
    }

    void addHeader(const HeaderSpec& spec) {
        std::uint8_t header[BLOCK_SIZE]{};
        auto put_string = [&](const std::string& text, std::size_t offset, std::size_t length) {
            if (text.size() > length)
                throw std::runtime_error("TarWriter: field too long at offset " +
                                         std::to_string(offset));
            std::memcpy(header + offset, text.data(), text.size());
        };
        auto put_octal = [&](std::size_t offset, std::size_t length, std::uint64_t value) {
            std::string digits;
            std::uint64_t v = value;
            do {
                digits.push_back(static_cast<char>('0' + (v & 7u)));
                v >>= 3;
            } while (v != 0);
            std::reverse(digits.begin(), digits.end());
            if (digits.size() > length - 1)
                throw std::runtime_error("TarWriter: octal field overflow");
            std::memset(header + offset, '0', length - 1);
            std::memcpy(header + offset + (length - 1 - digits.size()), digits.data(), digits.size());
            header[offset + length - 1] = '\0';
        };
        auto put_number = [&](std::size_t offset, std::size_t length, std::uint64_t value,
                               bool base256) {
            bool fits_octal = true;
            std::uint64_t probe = value;
            std::size_t octal_digits = 0;
            do { ++octal_digits; probe >>= 3; } while (probe != 0);
            if (octal_digits > length - 1) fits_octal = false;
            if (base256 || !fits_octal) {
                std::vector<std::uint8_t> encoded = encodeBase256(value, length);
                std::memcpy(header + offset, encoded.data(), length);
            } else {
                put_octal(offset, length, value);
            }
        };

        put_string(spec.name, 0, 100);
        put_octal(100, 8, spec.mode);
        put_octal(108, 8, spec.uid);
        put_octal(116, 8, spec.gid);
        put_number(124, 12, spec.size, spec.base256_size);
        put_number(136, 12, spec.mtime, spec.base256_mtime);
        std::memset(header + CHECKSUM_OFFSET, ' ', CHECKSUM_LENGTH);
        header[156] = spec.type_override ? spec.type_override
                                         : static_cast<std::uint8_t>(spec.typeflag);
        put_string(spec.linkname, 157, 100);
        put_string(spec.magic, 257, 6);
        header[263] = '0';
        header[264] = '0';
        put_string(spec.uname, 265, 32);
        put_string(spec.gname, 297, 32);
        put_octal(329, 8, spec.devmajor);
        put_octal(337, 8, spec.devminor);
        put_string(spec.prefix, 345, 155);

        std::uint64_t unsigned_sum = 0;
        std::int64_t signed_sum = 0;
        for (std::size_t i = 0; i < BLOCK_SIZE; ++i) {
            unsigned_sum += header[i];
            signed_sum += static_cast<std::int64_t>(static_cast<std::int8_t>(header[i]));
        }
        std::uint64_t checksum = spec.signed_checksum
                                     ? static_cast<std::uint64_t>(signed_sum)
                                     : unsigned_sum;
        char checksum_field[8]{};
        std::snprintf(checksum_field, sizeof(checksum_field), "%06o",
                      static_cast<unsigned>(checksum));
        checksum_field[7] = ' ';  // canonical field: 6 octal digits, NUL, space
        std::memcpy(header + CHECKSUM_OFFSET, checksum_field, 8);
        if (spec.corrupt_checksum) {
            header[CHECKSUM_OFFSET + 5] =
                static_cast<std::uint8_t>((header[CHECKSUM_OFFSET + 5] - '0' + 1) % 8 + '0');
        }
        appendBlock(header);
    }

    static std::string paxRecord(const std::string& key, const std::string& value) {
        std::string rest = " " + key + "=" + value + "\n";
        std::uint64_t length = static_cast<std::uint64_t>(rest.size()) + 1;
        while (std::to_string(length).size() + rest.size() != length)
            length = static_cast<std::uint64_t>(std::to_string(length).size()) +
                     static_cast<std::uint64_t>(rest.size());
        return std::to_string(length) + rest;
    }

    static std::string paxEncode(const std::vector<std::pair<std::string, std::string>>& records) {
        std::string payload;
        for (const auto& [key, value] : records) payload += paxRecord(key, value);
        return payload;
    }

    void addPax(const std::vector<std::pair<std::string, std::string>>& records,
                 bool global = false,
                 const std::string& pax_name = "") {
        std::string payload = paxEncode(records);
        HeaderSpec spec;
        spec.name = pax_name.empty() ? (global ? "PaxHeaders/global" : "PaxHeaders/entry")
                                    : pax_name;
        spec.typeflag = global ? static_cast<unsigned>('g') : static_cast<unsigned>('x');
        spec.mode = 0600;
        spec.size = payload.size();
        addHeader(spec);
        addPayload(payload);
    }

    void addPaxRaw(const std::string& payload, char type = 'x',
                   const std::string& pax_name = "PaxHeaders/raw") {
        HeaderSpec spec;
        spec.name = pax_name;
        spec.typeflag = static_cast<unsigned>(type);
        spec.mode = 0600;
        spec.size = payload.size();
        addHeader(spec);
        addPayload(payload);
    }

    void addGnuLong(const std::string& long_value, char type = 'L') {
        std::string payload = long_value;
        payload.push_back('\0');
        HeaderSpec spec;
        spec.name = type == 'L' ? "./@LongLink" : "./@LongLink";
        spec.typeflag = static_cast<unsigned>(type);
        spec.mode = 0644;
        spec.size = payload.size();
        addHeader(spec);
        addPayload(payload);
    }

    const std::vector<std::uint8_t>& data() const { return out_; }
    std::vector<std::uint8_t> take() { return std::move(out_); }
    std::size_t size() const { return out_.size(); }

    void writeToFile(const std::string& path) const {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) throw std::runtime_error("cannot write " + path);
        file.write(reinterpret_cast<const char*>(out_.data()),
                   static_cast<std::streamsize>(out_.size()));
    }

private:
    std::vector<std::uint8_t> out_;
};

// ---------------------------------------------------------------------------
// Trace collection and canonical comparison
// ---------------------------------------------------------------------------

struct SliceSnapshot {
    std::uint64_t logical_offset = 0;
    std::vector<std::uint8_t> bytes;
};

struct RecordSnapshot {
    std::string key;
    std::string value;
    std::uint64_t record_offset = 0;
    std::uint64_t value_offset = 0;
    std::uint64_t end_offset = 0;
};

struct EntrySnapshot {
    std::string name;
    std::string linkname;
    std::string uname;
    std::string gname;
    std::string magic;
    unsigned typeflag = 0;
    std::uint32_t mode = 0;
    std::uint64_t uid = 0, gid = 0, size = 0, mtime = 0, atime = 0, ctime = 0;
    std::uint64_t devmajor = 0, devminor = 0;
    bool pax_applied = false;
    bool gnu_long_name = false;
    bool gnu_long_link = false;
    bool sparse = false;
    PathSafety safety{};
    std::uint64_t header_offset = 0, data_offset = 0;
    std::vector<RecordSnapshot> global_pax;
    std::vector<RecordSnapshot> local_pax;
    std::vector<SparseExtent> extents;
    std::uint64_t logical_size = 0;
    std::uint64_t map_value_offset = 0;
    std::vector<SliceSnapshot> slices;
    std::vector<std::uint8_t> reconstructed;
};

struct Trace {
    std::vector<EntrySnapshot> entries;
    bool end_seen = false;
    bool failed = false;
    Error error;
};

inline RecordSnapshot snapshotRecord(const PaxRecord& record) {
    return {record.key, record.value, record.record_offset, record.value_offset, record.end_offset};
}

inline EntrySnapshot snapshotEntry(const EntryInfo& entry) {
    EntrySnapshot snapshot;
    snapshot.name = entry.name;
    snapshot.linkname = entry.linkname;
    snapshot.uname = entry.uname;
    snapshot.gname = entry.gname;
    snapshot.magic = entry.magic;
    snapshot.typeflag = entry.typeflag;
    snapshot.mode = entry.mode;
    snapshot.uid = entry.uid;
    snapshot.gid = entry.gid;
    snapshot.size = entry.size;
    snapshot.mtime = entry.mtime;
    snapshot.atime = entry.atime;
    snapshot.ctime = entry.ctime;
    snapshot.devmajor = entry.devmajor;
    snapshot.devminor = entry.devminor;
    snapshot.pax_applied = entry.pax_applied;
    snapshot.gnu_long_name = entry.gnu_long_name;
    snapshot.gnu_long_link = entry.gnu_long_link;
    snapshot.sparse = entry.sparse;
    snapshot.safety = entry.safety;
    snapshot.header_offset = entry.header_offset;
    snapshot.data_offset = entry.data_offset;
    if (entry.pax_global)
        for (const PaxRecord& record : *entry.pax_global)
            snapshot.global_pax.push_back(snapshotRecord(record));
    if (entry.pax_local)
        for (const PaxRecord& record : *entry.pax_local)
            snapshot.local_pax.push_back(snapshotRecord(record));
    snapshot.extents = entry.sparse_map.extents;
    snapshot.logical_size = entry.sparse_map.logical_size;
    snapshot.map_value_offset = entry.sparse_map.value_offset;
    return snapshot;
}

class TraceHandler : public Handler {
public:
    explicit TraceHandler(Trace& trace) : trace_(trace) {}

    void on_entry(const EntryInfo& entry) override {
        trace_.entries.push_back(snapshotEntry(entry));
        current_ = &trace_.entries.back();
    }

    void on_data(const DataSlice& slice) override {
        if (current_ == nullptr) throw std::runtime_error("data before entry");
        SliceSnapshot recorded{slice.logical_offset,
                               std::vector<std::uint8_t>(slice.bytes.begin(), slice.bytes.end())};
        std::uint64_t end = slice.logical_offset + static_cast<std::uint64_t>(slice.bytes.size());
        if (current_->reconstructed.size() < static_cast<std::size_t>(end))
            current_->reconstructed.resize(static_cast<std::size_t>(end), 0);
        if (!slice.bytes.empty()) {
            std::memcpy(current_->reconstructed.data() + slice.logical_offset,
                        slice.bytes.data(), slice.bytes.size());
        }
        current_->slices.push_back(std::move(recorded));
    }

    void on_entry_end(const EntryInfo&) override { current_ = nullptr; }
    void on_end() override { trace_.end_seen = true; }

private:
    Trace& trace_;
    EntrySnapshot* current_ = nullptr;
};

enum class FeedStrategy {
    Whole,
    Byte,
    Block512,
    Fixed3,
    Fixed7,
    Fixed64,
    Fixed511,
    Fixed513,
    Random,
};

inline const char* strategyName(FeedStrategy strategy) {
    switch (strategy) {
    case FeedStrategy::Whole: return "whole";
    case FeedStrategy::Byte: return "byte";
    case FeedStrategy::Block512: return "block512";
    case FeedStrategy::Fixed3: return "fixed3";
    case FeedStrategy::Fixed7: return "fixed7";
    case FeedStrategy::Fixed64: return "fixed64";
    case FeedStrategy::Fixed511: return "fixed511";
    case FeedStrategy::Fixed513: return "fixed513";
    case FeedStrategy::Random: return "random";
    }
    return "?";
}

inline Trace runTrace(const std::vector<std::uint8_t>& archive,
                      FeedStrategy strategy,
                      std::uint64_t seed = 0,
                      const Options& options = Options{}) {
    Trace trace;
    TraceHandler handler(trace);
    Parser parser(handler, options);

    auto feed_all = [&](std::size_t chunk_size) {
        std::size_t offset = 0;
        while (offset < archive.size()) {
            std::size_t take = std::min(chunk_size, archive.size() - offset);
            parser.feed(archive.data() + offset, take);
            offset += take;
        }
    };

    switch (strategy) {
    case FeedStrategy::Whole:
        parser.feed(archive.data(), archive.size());
        break;
    case FeedStrategy::Byte:
        feed_all(1);
        break;
    case FeedStrategy::Block512:
        feed_all(BLOCK_SIZE);
        break;
    case FeedStrategy::Fixed3: feed_all(3); break;
    case FeedStrategy::Fixed7: feed_all(7); break;
    case FeedStrategy::Fixed64: feed_all(64); break;
    case FeedStrategy::Fixed511: feed_all(511); break;
    case FeedStrategy::Fixed513: feed_all(513); break;
    case FeedStrategy::Random: {
        std::mt19937_64 rng(seed);
        std::size_t offset = 0;
        while (offset < archive.size()) {
            std::size_t chunk = 1 + static_cast<std::size_t>(rng() % 4096);
            std::size_t take = std::min(chunk, archive.size() - offset);
            parser.feed(archive.data() + offset, take);
            offset += take;
        }
        break;
    }
    }
    parser.finish();
    trace.failed = !parser.ok();
    trace.error = parser.last_error();
    return trace;
}

inline std::vector<std::string> diffTraces(const Trace& expected, const Trace& actual) {
    std::vector<std::string> diffs;
    if (expected.end_seen != actual.end_seen)
        diffs.push_back("end_seen differs");
    if (expected.failed != actual.failed)
        diffs.push_back(std::string("failed differs: expected=") + (expected.failed ? "true" : "false") +
                        " actual=" + (actual.failed ? "true" : "false"));
    if (expected.error.kind != actual.error.kind)
        diffs.push_back(std::string("error kind differs: expected ") +
                        errorKindName(expected.error.kind) + " actual " + errorKindName(actual.error.kind));
    if (expected.error.offset != actual.error.offset)
        diffs.push_back("error offset differs: expected " + std::to_string(expected.error.offset) +
                        " actual " + std::to_string(actual.error.offset));
    if (expected.error.message != actual.error.message)
        diffs.push_back("error message differs: expected '" + expected.error.message +
                        "' actual '" + actual.error.message + "'");
    if (expected.entries.size() != actual.entries.size()) {
        diffs.push_back("entry count differs: expected " +
                        std::to_string(expected.entries.size()) + " actual " +
                        std::to_string(actual.entries.size()));
        return diffs;
    }
    for (std::size_t i = 0; i < expected.entries.size(); ++i) {
        const EntrySnapshot& a = expected.entries[i];
        const EntrySnapshot& b = actual.entries[i];
        auto check_str = [&](const char* field, const std::string& x, const std::string& y) {
            if (x != y)
                diffs.push_back("entry[" + std::to_string(i) + "]." + field + " differs: '" + x +
                                "' vs '" + y + "'");
        };
        auto check_u64 = [&](const char* field, std::uint64_t x, std::uint64_t y) {
            if (x != y)
                diffs.push_back("entry[" + std::to_string(i) + "]." + field + " differs: " +
                                std::to_string(x) + " vs " + std::to_string(y));
        };
        check_str("name", a.name, b.name);
        check_str("linkname", a.linkname, b.linkname);
        check_str("uname", a.uname, b.uname);
        check_str("gname", a.gname, b.gname);
        check_str("magic", a.magic, b.magic);
        if (a.typeflag != b.typeflag) diffs.push_back("typeflag differs");
        if (a.mode != b.mode) diffs.push_back("mode differs");
        check_u64("uid", a.uid, b.uid);
        check_u64("gid", a.gid, b.gid);
        check_u64("size", a.size, b.size);
        check_u64("mtime", a.mtime, b.mtime);
        check_u64("atime", a.atime, b.atime);
        check_u64("ctime", a.ctime, b.ctime);
        check_u64("devmajor", a.devmajor, b.devmajor);
        check_u64("devminor", a.devminor, b.devminor);
        if (a.pax_applied != b.pax_applied) diffs.push_back("pax_applied differs");
        if (a.gnu_long_name != b.gnu_long_name) diffs.push_back("gnu_long_name differs");
        if (a.gnu_long_link != b.gnu_long_link) diffs.push_back("gnu_long_link differs");
        if (a.sparse != b.sparse) diffs.push_back("sparse differs");
        check_u64("header_offset", a.header_offset, b.header_offset);
        check_u64("data_offset", a.data_offset, b.data_offset);
        if (a.safety.name_absolute != b.safety.name_absolute) diffs.push_back("safety.name_absolute differs");
        if (a.safety.name_has_parent != b.safety.name_has_parent) diffs.push_back("safety.name_has_parent differs");
        if (a.safety.link_absolute != b.safety.link_absolute) diffs.push_back("safety.link_absolute differs");
        if (a.safety.link_has_parent != b.safety.link_has_parent) diffs.push_back("safety.link_has_parent differs");
        if (a.safety.link_escapes_root != b.safety.link_escapes_root)
            diffs.push_back("safety.link_escapes_root differs");
        if (a.global_pax.size() != b.global_pax.size() || a.local_pax.size() != b.local_pax.size()) {
            diffs.push_back("pax table size differs");
        } else {
            auto check_records = [&](const char* table, const std::vector<RecordSnapshot>& x,
                                      const std::vector<RecordSnapshot>& y) {
                for (std::size_t r = 0; r < x.size(); ++r) {
                    if (x[r].key != y[r].key || x[r].value != y[r].value ||
                        x[r].record_offset != y[r].record_offset ||
                        x[r].value_offset != y[r].value_offset ||
                        x[r].end_offset != y[r].end_offset) {
                        diffs.push_back("entry[" + std::to_string(i) + "]." + table + "[" +
                                        std::to_string(r) + "] differs");
                    }
                }
            };
            check_records("global_pax", a.global_pax, b.global_pax);
            check_records("local_pax", a.local_pax, b.local_pax);
        }
        if (a.extents.size() != b.extents.size()) {
            diffs.push_back("sparse extent count differs");
        } else {
            for (std::size_t e = 0; e < a.extents.size(); ++e) {
                if (a.extents[e].offset != b.extents[e].offset ||
                    a.extents[e].size != b.extents[e].size ||
                    a.extents[e].offset_token_offset != b.extents[e].offset_token_offset ||
                    a.extents[e].size_token_offset != b.extents[e].size_token_offset) {
                    diffs.push_back("sparse extent[" + std::to_string(e) + "] differs");
                }
            }
        }
        check_u64("logical_size", a.logical_size, b.logical_size);
        check_u64("map_value_offset", a.map_value_offset, b.map_value_offset);
        if (a.reconstructed != b.reconstructed)
            diffs.push_back("reconstructed payload differs (len " +
                            std::to_string(a.reconstructed.size()) + " vs " +
                            std::to_string(b.reconstructed.size()) + ")");
    }
    return diffs;
}

inline void assertChunkInvariant(const std::vector<std::uint8_t>& archive,
                                const std::string& context,
                                std::vector<std::string>* failures = nullptr) {
    Trace baseline = runTrace(archive, FeedStrategy::Whole);
    FeedStrategy strategies[] = {
        FeedStrategy::Byte, FeedStrategy::Block512, FeedStrategy::Fixed3,
        FeedStrategy::Fixed7, FeedStrategy::Fixed64, FeedStrategy::Fixed511,
        FeedStrategy::Fixed513, FeedStrategy::Random, FeedStrategy::Random,
        FeedStrategy::Random};
    std::uint64_t seeds[] = {1, 2, 3, 0xDEADBEEFULL, 0xCAFEBABEULL};
    int seed_index = 0;
    for (FeedStrategy strategy : strategies) {
        std::uint64_t seed = 0;
        if (strategy == FeedStrategy::Random) seed = seeds[seed_index++ % 5];
        Trace candidate = runTrace(archive, strategy, seed);
        std::vector<std::string> diffs = diffTraces(baseline, candidate);
        if (!diffs.empty()) {
            std::ostringstream out;
            out << "chunk invariant violated for " << context << " strategy="
                << strategyName(strategy) << " seed=" << seed << ":\n";
            for (const std::string& diff : diffs) out << "  - " << diff << "\n";
            if (failures) {
                failures->push_back(out.str());
            } else {
                throw std::runtime_error(out.str());
            }
        }
    }
}

}  // namespace tsu
