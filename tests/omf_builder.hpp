// Minimal little-endian OMF image builder used by the unit tests. It emits
// correctly checksummed frames and the exact wire encodings understood by
// omf386::Scanner (TIS OMF 1.1 / IBM OMF-386).
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace omftest {

class Writer {
public:
    std::vector<std::uint8_t> bytes;

    void u8(std::uint8_t value) { bytes.push_back(value); }

    void u16(std::uint16_t value) {
        bytes.push_back(static_cast<std::uint8_t>(value & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    }

    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void raw(const std::uint8_t* data, std::size_t length) {
        bytes.insert(bytes.end(), data, data + length);
    }

    void raw(const std::vector<std::uint8_t>& data) {
        bytes.insert(bytes.end(), data.begin(), data.end());
    }

    /// OMF length-prefixed (1-byte) string.
    void str(const std::string& value) {
        u8(static_cast<std::uint8_t>(value.size()));
        raw(reinterpret_cast<const std::uint8_t*>(value.data()), value.size());
    }

    /// OMF 1/2-byte index encoding: ((first & 0x7F) << 8) | second.
    void index(std::uint32_t value) {
        if (value < 0x80u) {
            u8(static_cast<std::uint8_t>(value));
        } else {
            u8(static_cast<std::uint8_t>(0x80u | ((value >> 8) & 0x7Fu)));
            u8(static_cast<std::uint8_t>(value & 0xFFu));
        }
    }

    std::size_t size() const { return bytes.size(); }
};

class OmfImage {
public:
    /// Append a complete record frame with a valid mod-256 checksum.
    void emit(std::uint8_t type, const std::vector<std::uint8_t>& payload) {
        std::uint8_t sum = static_cast<std::uint8_t>(
            type + static_cast<std::uint8_t>(payload.size() & 0xFFu) +
            static_cast<std::uint8_t>((payload.size() >> 8) & 0xFFu));
        for (std::uint8_t byte : payload) sum = static_cast<std::uint8_t>(sum + byte);
        std::uint8_t checksum = static_cast<std::uint8_t>(0u - sum);
        image_.push_back(type);
        image_.push_back(static_cast<std::uint8_t>(payload.size() & 0xFFu));
        image_.push_back(static_cast<std::uint8_t>((payload.size() >> 8) & 0xFFu));
        image_.insert(image_.end(), payload.begin(), payload.end());
        image_.push_back(checksum);
    }

    void emit(std::uint8_t type, const Writer& payload) { emit(type, payload.bytes); }

    void append_raw(const std::vector<std::uint8_t>& raw) {
        image_.insert(image_.end(), raw.begin(), raw.end());
    }

    const std::vector<std::uint8_t>& data() const { return image_; }
    std::vector<std::uint8_t> take() { return std::move(image_); }

    // ------------------------------------------------------------- records

    void theadr(const std::string& module_name, bool lheadr = false) {
        Writer w;
        w.str(module_name);
        emit(lheadr ? 0x82u : 0x80u, w);
    }

    void lnames(const std::vector<std::string>& names) {
        Writer w;
        for (const std::string& name : names) w.str(name);
        emit(0x96u, w);
    }

    void segdef16(std::uint8_t acbp, std::uint16_t length,
                  std::uint32_t name_index, std::uint32_t class_index,
                  std::uint32_t overlay_index = 0) {
        Writer w;
        w.u8(acbp);
        w.u16(length);
        w.index(name_index);
        w.index(class_index);
        w.index(overlay_index);
        emit(0x98u, w);
    }

    void segdef32(std::uint8_t acbp, std::uint32_t length,
                  std::uint32_t name_index, std::uint32_t class_index,
                  std::uint32_t overlay_index = 0) {
        Writer w;
        w.u8(acbp);
        w.u32(length);
        w.index(name_index);
        w.index(class_index);
        w.index(overlay_index);
        emit(0x99u, w);
    }

    void grpdef(std::uint32_t group_name_index,
                const std::vector<std::uint32_t>& segment_indices) {
        Writer w;
        w.index(group_name_index);
        for (std::uint32_t segment : segment_indices) {
            w.u8(0xFFu);  // mandatory group component type
            w.index(segment);
        }
        emit(0x9Au, w);
    }

    void extdef(const std::vector<std::string>& names) {
        Writer w;
        for (const std::string& name : names) {
            w.str(name);
            w.index(0);  // no TYPDEF type
        }
        emit(0x8Cu, w);
    }

    struct PublicSymbolSpec {
        std::string name;
        std::uint64_t offset = 0;
        std::uint32_t type_index = 0;
    };

    void pubdef(std::uint32_t base_group, std::uint32_t base_segment,
                std::uint64_t base_offset,
                const std::vector<PublicSymbolSpec>& symbols, bool wide = false) {
        Writer w;
        w.index(base_group);
        w.index(base_segment);
        if (wide) w.u32(static_cast<std::uint32_t>(base_offset));
        else w.u16(static_cast<std::uint16_t>(base_offset));
        for (const PublicSymbolSpec& sym : symbols) {
            w.str(sym.name);
            if (wide) w.u32(static_cast<std::uint32_t>(sym.offset));
            else w.u16(static_cast<std::uint16_t>(sym.offset));
            w.index(sym.type_index);
        }
        emit(wide ? 0x91u : 0x90u, w);
    }

    void ledata(std::uint8_t type, std::uint32_t segment_index,
                std::uint64_t offset, const std::vector<std::uint8_t>& content) {
        Writer w;
        w.index(segment_index);
        if (type == 0xA1u) w.u32(static_cast<std::uint32_t>(offset));
        else w.u16(static_cast<std::uint16_t>(offset));
        w.raw(content);
        emit(type, w);
    }

    void lidata(std::uint8_t type, std::uint32_t segment_index,
                std::uint64_t offset, const Writer& root_block) {
        Writer w;
        w.index(segment_index);
        if (type == 0xA3u) w.u32(static_cast<std::uint32_t>(offset));
        else w.u16(static_cast<std::uint16_t>(offset));
        w.raw(root_block.bytes);
        emit(type, w);
    }

    void fixupp(const Writer& payload, bool wide = false) {
        emit(wide ? 0x9Du : 0x9Cu, payload);
    }

    void modend(bool wide = false) {
        Writer w;
        w.u8(0x00);  // no start address / flags
        emit(wide ? 0x8Bu : 0x8Au, w);
    }

    /// Leaf LIDATA DataBlock: BlockCount == 0, pattern = [len][bytes].
    static Writer lidata_leaf(std::uint64_t repeat,
                              const std::vector<std::uint8_t>& pattern,
                              bool wide_repeat = false) {
        Writer w;
        if (wide_repeat) w.u32(static_cast<std::uint32_t>(repeat));
        else w.u16(static_cast<std::uint16_t>(repeat));
        w.u16(0);  // BlockCount = 0 -> leaf pattern
        w.u8(static_cast<std::uint8_t>(pattern.size()));
        w.raw(pattern);
        return w;
    }

    /// Internal LIDATA DataBlock wrapping exactly one child (chain builder).
    static Writer lidata_chain_node(std::uint64_t repeat, const Writer& child,
                                    bool wide_repeat = false) {
        Writer w;
        if (wide_repeat) w.u32(static_cast<std::uint32_t>(repeat));
        else w.u16(static_cast<std::uint16_t>(repeat));
        w.u16(1);  // BlockCount = 1 -> one recursive child
        w.raw(child.bytes);
        return w;
    }

    /// Build a deep single-child chain ending in a one-byte leaf.
    static Writer lidata_chain(std::size_t node_count, std::uint16_t repeat_each,
                               std::uint8_t leaf_byte = 0xAA) {
        Writer root = lidata_leaf(repeat_each, std::vector<std::uint8_t>{leaf_byte});
        for (std::size_t depth = 1; depth < node_count; ++depth) {
            root = lidata_chain_node(repeat_each, root);
        }
        return root;
    }

    /// THREAD subrecord bytes: [0 D 0 METHOD(3) THRED(2)] + optional index.
    static Writer thread_subrecord(bool is_frame, std::uint8_t method,
                                   std::uint8_t slot, std::uint32_t index = 0) {
        Writer w;
        std::uint8_t marker = static_cast<std::uint8_t>(
            (is_frame ? 0x40u : 0x00u) | ((method & 0x07u) << 2) | (slot & 0x03u));
        w.u8(marker);
        if (method <= 2) w.index(index);
        return w;
    }

    /// LOCAT field bytes for a 10-bit data offset and LOC type.
    static void write_locat(Writer& w, std::uint32_t offset10, std::uint8_t loc,
                            std::uint8_t mode = 0) {
        w.u8(static_cast<std::uint8_t>(
            0x80u | ((mode & 0x01u) << 6) | ((loc & 0x0Fu) << 2) |
            ((offset10 >> 8) & 0x03u)));
        w.u8(static_cast<std::uint8_t>(offset10 & 0xFFu));
    }

    /// Explicit FIXUP subrecord with caller-supplied FIXDAT and trailing
    /// specifier bytes.
    static Writer fixup_subrecord(std::uint32_t offset10, std::uint8_t loc,
                                  std::uint8_t fixdat, const Writer& trailing,
                                  std::uint8_t mode = 0) {
        Writer w;
        write_locat(w, offset10, loc, mode);
        w.u8(fixdat);
        w.raw(trailing.bytes);
        return w;
    }

private:
    std::vector<std::uint8_t> image_;
};

}  // namespace omftest
