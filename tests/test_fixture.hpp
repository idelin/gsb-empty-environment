#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace dotnet_audit {
namespace test {

inline void put_u16(std::vector<uint8_t>& buf, std::size_t offset,
                    uint16_t value) {
    buf[offset] = static_cast<uint8_t>(value & 0xFFu);
    buf[offset + 1u] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

inline void put_u32(std::vector<uint8_t>& buf, std::size_t offset,
                    uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        buf[offset + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
    }
}

inline void put_u64(std::vector<uint8_t>& buf, std::size_t offset,
                    uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        buf[offset + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>((value >> (i * 8)) & 0xFFu);
    }
}

struct FixtureOptions {
    bool pe32_plus = true;
    bool strong_name_signed = true;
    bool il_only = true;
    bool native_entry_point = false;
    bool zero_strong_name = false;
    bool add_minus_stream = false;
    bool wide_heaps = false;
};

struct Fixture {
    std::vector<uint8_t> image;
    std::size_t cor20_offset = 0;
    std::size_t metadata_offset = 0;
    uint32_t metadata_rva = 0;
    std::size_t strong_name_offset = 0;
    std::size_t methoddef_name_index_offset = 0;  // offset inside image
    std::size_t methoddef_sig_index_offset = 0;
    std::size_t strings_stream_file_offset = 0;
    std::size_t blob_stream_file_offset = 0;
    std::size_t blob_stream_header_size_field = 0;
    std::size_t tilde_stream_header_offset = 0;
    std::size_t tilde_stream_size_field = 0;
    std::size_t assembly_pk_index_offset = 0;
    std::size_t strong_name_size_field = 0;
    std::size_t strong_name_rva_field = 0;
    std::size_t flags_field = 0;
    std::size_t entry_point_field = 0;
    std::size_t section_table_begin = 0;
    std::size_t blob_pk_payload_offset = 0;
    std::size_t blob_method_sig_payload_offset = 0;
    std::size_t blob_pk_length_offset = 0;
    std::vector<std::pair<std::string, std::size_t>> stream_headers;
    std::vector<uint8_t> public_key_blob;
};

class FixtureBuilder {
public:
    explicit FixtureBuilder(FixtureOptions options = FixtureOptions{})
        : options_(options) {}

    Fixture build() {
        build_heaps();
        build_tables();
        build_streams();
        build_image();
        return fixture_;
    }

private:
    static constexpr uint32_t kSectionRva = 0x2000u;
    static constexpr std::size_t kFileAlign = 0x200u;
    static constexpr uint32_t kTextCharacteristics = 0x60000020u;

    FixtureOptions options_;
    Fixture fixture_;

    std::vector<uint8_t> strings_;
    std::vector<uint8_t> guid_;
    std::vector<uint8_t> blob_;
    std::vector<uint8_t> tables_;
    std::vector<uint8_t> metadata_;

    uint32_t module_name_ = 0;
    uint32_t type_name_ = 0;
    uint32_t method_name_ = 0;
    uint32_t assembly_name_ = 0;
    uint32_t culture_ = 0;
    uint32_t method_sig_index_ = 0;
    uint32_t memberref_sig_index_ = 0;
    uint32_t ca_value_index_ = 0;
    uint32_t hash_index_ = 0;
    uint32_t public_key_index_ = 0;
    std::vector<uint8_t> public_key_;

    std::size_t methoddef_rva_offset_ = 0;
    std::size_t methoddef_name_index_offset_ = 0;
    std::size_t methoddef_sig_index_offset_ = 0;
    std::size_t memberref_sig_field_offset_ = 0;
    std::size_t ca_value_field_offset_ = 0;
    std::size_t assembly_pk_index_offset_ = 0;
    std::size_t assembly_name_field_offset_ = 0;
    std::size_t assemblyref_hash_field_offset_ = 0;

    uint32_t intern_string(const char* text) {
        const uint32_t index = static_cast<uint32_t>(strings_.size());
        while (*text != '\0') {
            strings_.push_back(static_cast<uint8_t>(*text));
            ++text;
        }
        strings_.push_back(0u);
        return index;
    }

    uint32_t add_blob(const std::vector<uint8_t>& payload) {
        const uint32_t index = static_cast<uint32_t>(blob_.size());
        if (payload.size() <= 0x7Fu) {
            blob_.push_back(static_cast<uint8_t>(payload.size()));
        } else {
            const uint16_t encoded =
                static_cast<uint16_t>(0x8000u | payload.size());
            blob_.push_back(static_cast<uint8_t>(encoded >> 8));
            blob_.push_back(static_cast<uint8_t>(encoded & 0xFFu));
        }
        blob_.insert(blob_.end(), payload.begin(), payload.end());
        return index;
    }

    void emit_u16(uint16_t value) {
        tables_.push_back(static_cast<uint8_t>(value & 0xFFu));
        tables_.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
    }

    void emit_u32(uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            tables_.push_back(
                static_cast<uint8_t>((value >> (i * 8)) & 0xFFu));
        }
    }

    void emit_heap_index(uint32_t value, bool wide) {
        if (wide) {
            emit_u32(value);
        } else {
            emit_u16(static_cast<uint16_t>(value));
        }
    }

    void build_heaps() {
        strings_.push_back(0u);  // index 0 = empty string
        blob_.push_back(0u);     // index 0 = empty blob

        module_name_ = intern_string("TestModule");
        type_name_ = intern_string("<Module>");
        method_name_ = intern_string("Main");
        assembly_name_ = intern_string("TestAssembly");
        culture_ = intern_string("neutral");

        method_sig_index_ = add_blob(std::vector<uint8_t>{0x00u, 0x01u});
        memberref_sig_index_ = add_blob(std::vector<uint8_t>{0x0Au});
        ca_value_index_ = add_blob(std::vector<uint8_t>{0x01u, 0x00u});
        hash_index_ = add_blob(std::vector<uint8_t>{0x00u});

        // ECMA-335 II.23.2.1 PublicKey blob header (0x00 0x24 0x00 0x00)
        // followed by deterministic RSA key material for fixture purposes.
        public_key_.clear();
        public_key_.push_back(0x00u);
        public_key_.push_back(0x24u);
        public_key_.push_back(0x00u);
        public_key_.push_back(0x00u);
        for (int i = 0; i < 156; ++i) {
            public_key_.push_back(
                static_cast<uint8_t>(0x10u +
                                     static_cast<uint8_t>(i % 200)));
        }
        public_key_index_ = add_blob(public_key_);
        fixture_.public_key_blob = public_key_;
    }

    void build_tables() {
        const bool wide = options_.wide_heaps;
        tables_.assign(24u, 0u);  // #~ header, filled in build_streams

        const uint32_t row_counts[] = {1u, 1u, 1u, 1u, 1u, 1u, 1u, 1u};
        for (uint32_t count : row_counts) {
            emit_u32(count);
        }

        // Module(0x00): Generation, Name(String), Mvid, EncId, EncBaseId.
        emit_u16(0u);
        emit_heap_index(module_name_, wide);
        emit_heap_index(0u, wide);
        emit_heap_index(0u, wide);
        emit_heap_index(0u, wide);

        // TypeDef(0x02): Flags, Name, Namespace, Extends(tag 0),
        // FieldList(end=1), MethodList(1).
        emit_u32(0u);
        emit_heap_index(type_name_, wide);
        emit_heap_index(0u, wide);
        emit_u16(0u);
        emit_u16(1u);
        emit_u16(1u);

        // MethodDef(0x06): RVA, ImplFlags, Flags, Name, Signature, ParamList.
        methoddef_rva_offset_ = tables_.size();
        emit_u32(0u);
        emit_u16(0u);
        emit_u16(0x16u);
        methoddef_name_index_offset_ = tables_.size();
        emit_heap_index(method_name_, wide);
        methoddef_sig_index_offset_ = tables_.size();
        emit_heap_index(method_sig_index_, wide);
        emit_u16(2u);  // one Param row -> end list index

        // Param(0x08): Flags, Sequence, Name.
        emit_u16(0u);
        emit_u16(0u);
        emit_heap_index(0u, wide);

        // MemberRef(0x0A): Class(MemberRefParent tag 1 = TypeRef),
        // Name, Signature blob.
        emit_u16(1u);
        emit_heap_index(method_name_, wide);
        memberref_sig_field_offset_ = tables_.size();
        emit_heap_index(memberref_sig_index_, wide);

        // CustomAttribute(0x0C): Parent(MethodDef coded 0),
        // Type(CustomAttributeType tag 2 => MemberRef coded 2), Value.
        emit_u16(0u);
        emit_u16(static_cast<uint16_t>((1u << 3) | 2u));
        ca_value_field_offset_ = tables_.size();
        emit_heap_index(ca_value_index_, wide);

        // Assembly(0x20): HashAlgId, Major, Minor, Build, Revision, Flags,
        // PublicKey blob, Name, Culture.
        emit_u32(0x00008004u);
        emit_u16(1u);
        emit_u16(0u);
        emit_u16(0u);
        emit_u16(0u);
        emit_u32(0u);
        assembly_pk_index_offset_ = tables_.size();
        emit_heap_index(public_key_index_, wide);
        assembly_name_field_offset_ = tables_.size();
        emit_heap_index(assembly_name_, wide);
        emit_heap_index(culture_, wide);

        // AssemblyRef(0x23): Major, Minor, Build, Revision, Flags,
        // PublicKeyOrToken(0), Name, Culture, HashValue blob.
        emit_u16(1u);
        emit_u16(0u);
        emit_u16(0u);
        emit_u16(0u);
        emit_u32(0u);
        emit_heap_index(0u, wide);
        emit_heap_index(assembly_name_, wide);
        emit_heap_index(culture_, wide);
        assemblyref_hash_field_offset_ = tables_.size();
        emit_heap_index(hash_index_, wide);
    }

    void build_streams() {
        // Fill #~ header fields.
        put_u32(tables_, 0u, 0u);
        tables_[4u] = 2u;  // MajorVersion
        tables_[5u] = 0u;  // MinorVersion
        tables_[6u] = options_.wide_heaps ? 0x07u : 0x00u;
        tables_[7u] = 0u;
        const uint64_t valid_mask =
            (1ULL << 0x00) | (1ULL << 0x02) | (1ULL << 0x06) |
            (1ULL << 0x08) | (1ULL << 0x0A) | (1ULL << 0x0C) |
            (1ULL << 0x20) | (1ULL << 0x23);
        put_u64(tables_, 8u, valid_mask);
        put_u64(tables_, 16u, 0u);  // Sorted

        struct StreamSpec {
            const char* name;
            const std::vector<uint8_t>* data;
        };
        std::vector<StreamSpec> specs = {
            {"#~", &tables_},
            {"#Strings", &strings_},
            {"#GUID", &guid_},
            {"#Blob", &blob_}};
        if (options_.add_minus_stream) {
            specs.push_back({"#-", &tables_});
        }

        const char* version = "v4.0.30319";
        const uint32_t version_len =
            static_cast<uint32_t>(std::strlen(version)) + 1u;
        const uint32_t version_padded =
            (version_len + 3u) & ~static_cast<uint32_t>(3u);
        std::size_t header_size = 16u + version_padded + 4u;
        for (const StreamSpec& spec : specs) {
            const std::size_t name_len = std::strlen(spec.name) + 1u;
            header_size +=
                8u + ((name_len + 3u) & ~static_cast<std::size_t>(3u));
        }

        std::size_t cursor = header_size;
        std::vector<std::size_t> stream_offsets;
        std::vector<std::size_t> stream_sizes;
        const std::size_t tilde_gap = 4u;
        for (const StreamSpec& spec : specs) {
            stream_offsets.push_back(cursor);
            stream_sizes.push_back(spec.data->size());
            cursor += spec.data->size();
            if (std::string(spec.name) == "#~") {
                cursor += tilde_gap;  // spare room for trailing-byte tests
            }
        }

        metadata_.assign(cursor, 0u);
        put_u32(metadata_, 0u, 0x424A5342u);  // BSJB
        put_u16(metadata_, 4u, 1u);           // MajorVersion
        put_u16(metadata_, 6u, 1u);           // MinorVersion
        put_u32(metadata_, 8u, 0u);           // Reserved
        put_u32(metadata_, 12u, version_len);
        for (uint32_t i = 0; i < version_len; ++i) {
            metadata_[16u + i] =
                static_cast<uint8_t>(version[i]);  // includes final NUL
        }
        put_u16(metadata_, 16u + version_padded, 0u);       // Flags
        put_u16(metadata_, 18u + version_padded,
                static_cast<uint16_t>(specs.size()));      // Streams

        std::size_t header_cursor = 20u + version_padded;
        for (std::size_t i = 0; i < specs.size(); ++i) {
            put_u32(metadata_, header_cursor,
                    static_cast<uint32_t>(stream_offsets[i]));
            put_u32(metadata_, header_cursor + 4u,
                    static_cast<uint32_t>(stream_sizes[i]));
            const std::size_t name_len =
                std::strlen(specs[i].name) + 1u;
            for (std::size_t c = 0; c < name_len; ++c) {
                metadata_[header_cursor + 8u + c] =
                    static_cast<uint8_t>(specs[i].name[c]);
            }
            if (specs[i].name == std::string("#~")) {
                fixture_.tilde_stream_header_offset = header_cursor;
                fixture_.tilde_stream_size_field = header_cursor + 4u;
            }
            if (specs[i].name == std::string("#Blob")) {
                fixture_.blob_stream_header_size_field = header_cursor + 4u;
            }
            const std::size_t name_padded =
                (name_len + 3u) & ~static_cast<std::size_t>(3u);
            fixture_.stream_headers.emplace_back(
                std::string(specs[i].name), header_cursor);
            header_cursor += 8u + name_padded;
        }

        for (std::size_t i = 0; i < specs.size(); ++i) {
            const std::vector<uint8_t>& body = *specs[i].data;
            for (std::size_t c = 0; c < body.size(); ++c) {
                metadata_[stream_offsets[i] + c] = body[c];
            }
            if (specs[i].name == std::string("#Strings")) {
                fixture_.strings_stream_file_offset = stream_offsets[i];
            } else if (specs[i].name == std::string("#Blob")) {
                fixture_.blob_stream_file_offset = stream_offsets[i];
            }
        }

        // Record image-relative offsets of interesting table fields.
        const std::size_t tilde_body =
            stream_offsets[0u];  // #~ is the first stream
        fixture_.methoddef_name_index_offset =
            tilde_body + methoddef_name_index_offset_;
        fixture_.methoddef_sig_index_offset =
            tilde_body + methoddef_sig_index_offset_;
        fixture_.assembly_pk_index_offset =
            tilde_body + assembly_pk_index_offset_;
        fixture_.blob_pk_payload_offset =
            fixture_.blob_stream_file_offset + public_key_index_;
        fixture_.blob_pk_length_offset =
            fixture_.blob_stream_file_offset + public_key_index_;
        fixture_.blob_method_sig_payload_offset =
            fixture_.blob_stream_file_offset + method_sig_index_;
        (void)methoddef_rva_offset_;
        (void)memberref_sig_field_offset_;
        (void)ca_value_field_offset_;
        (void)assembly_name_field_offset_;
        (void)assemblyref_hash_field_offset_;
    }

    void build_image() {
        const bool pe32_plus = options_.pe32_plus;
        const std::size_t optional_size = pe32_plus ? 240u : 224u;
        const std::size_t headers_size = kFileAlign;  // 0x200
        const std::size_t cor20_size = 72u;
        const std::size_t sn_size = 128u;
        const std::size_t text_raw_size =
            cor20_size + metadata_.size() + sn_size;
        const std::size_t file_size =
            headers_size +
            ((text_raw_size + kFileAlign - 1u) & ~(kFileAlign - 1u));

        fixture_.image.assign(file_size, 0u);
        auto& image = fixture_.image;

        // DOS header.
        image[0u] = 'M';
        image[1u] = 'Z';
        put_u32(image, 0x3Cu, 0x80u);

        const std::size_t pe_off = 0x80u;
        put_u32(image, pe_off, 0x00004550u);  // PE\0\0
        const std::size_t coff = pe_off + 4u;
        put_u16(image, coff,
                static_cast<uint16_t>(pe32_plus ? 0x8664u : 0x014Cu));
        put_u16(image, coff + 2u, 1u);  // NumberOfSections
        put_u16(image, coff + 16u,
                static_cast<uint16_t>(optional_size));
        put_u16(image, coff + 18u, 0x0022u);  // Characteristics

        const std::size_t opt = coff + 20u;
        put_u16(image, opt,
                static_cast<uint16_t>(pe32_plus ? 0x020Bu : 0x010Bu));
        image[opt + 2u] = 14u;  // MajorLinkerVersion
        image[opt + 3u] = 0u;
        const std::size_t section_align_off = opt + (pe32_plus ? 32u : 32u);
        put_u32(image, section_align_off, kSectionRva);
        put_u32(image, section_align_off + 4u,
                static_cast<uint32_t>(kFileAlign));
        const std::size_t image_base_off = opt + (pe32_plus ? 24u : 28u);
        if (pe32_plus) {
            put_u64(image, image_base_off, 0x140000000ULL);
        } else {
            put_u32(image, image_base_off, 0x00400000u);
        }
        const std::size_t size_headers_off = opt + 60u;
        put_u32(image, size_headers_off,
                static_cast<uint32_t>(headers_size));
        put_u32(image, size_headers_off + 4u,
                kSectionRva + static_cast<uint32_t>(text_raw_size));
        put_u32(image, opt + 68u,
                static_cast<uint32_t>(kSubsystemWindowsGui));

        const std::size_t dd_count_off = opt + (pe32_plus ? 108u : 92u);
        const std::size_t dd_off = opt + (pe32_plus ? 112u : 96u);
        put_u16(image, dd_count_off, 16u);

        const std::size_t section_table = opt + optional_size;
        fixture_.section_table_begin = section_table;

        const std::size_t cor20_off = headers_size;
        const std::size_t metadata_off = cor20_off + cor20_size;
        const std::size_t sn_off = metadata_off + metadata_.size();
        fixture_.cor20_offset = cor20_off;
        fixture_.metadata_offset = metadata_off;
        fixture_.strong_name_offset = sn_off;

        const uint32_t metadata_rva =
            kSectionRva + static_cast<uint32_t>(cor20_size);
        const uint32_t sn_rva =
            kSectionRva +
            static_cast<uint32_t>(cor20_size + metadata_.size());
        fixture_.metadata_rva = metadata_rva;

        // Data directory[14] = CLR Runtime Header.
        put_u32(image, dd_off + 14u * 8u, kSectionRva);
        put_u32(image, dd_off + 14u * 8u + 4u,
                static_cast<uint32_t>(cor20_size));

        // Section header (.text).
        image[section_table] = '.';
        image[section_table + 1u] = 't';
        image[section_table + 2u] = 'e';
        image[section_table + 3u] = 'x';
        image[section_table + 4u] = 't';
        put_u32(image, section_table + 8u,
                static_cast<uint32_t>(text_raw_size));
        put_u32(image, section_table + 12u, kSectionRva);
        put_u32(image, section_table + 16u,
                static_cast<uint32_t>(
                    (text_raw_size + kFileAlign - 1u) &
                    ~(kFileAlign - 1u)));
        put_u32(image, section_table + 20u,
                static_cast<uint32_t>(headers_size));
        put_u32(image, section_table + 36u, kTextCharacteristics);

        // IMAGE_COR20_HEADER.
        put_u32(image, cor20_off, 72u);  // cb
        put_u16(image, cor20_off + 4u, 2u);
        put_u16(image, cor20_off + 6u, 5u);
        put_u32(image, cor20_off + 8u, metadata_rva);
        put_u32(image, cor20_off + 12u,
                static_cast<uint32_t>(metadata_.size()));
        uint32_t flags = 0u;
        if (options_.il_only) {
            flags |= 0x00000001u;
        }
        if (options_.strong_name_signed) {
            flags |= 0x00000008u;
        }
        if (options_.native_entry_point) {
            flags |= 0x00000010u;
        }
        fixture_.flags_field = cor20_off + 16u;
        put_u32(image, cor20_off + 16u, flags);
        fixture_.entry_point_field = cor20_off + 20u;
        put_u32(image, cor20_off + 20u, 0u);
        fixture_.strong_name_rva_field = cor20_off + 24u;
        fixture_.strong_name_size_field = cor20_off + 28u;
        put_u32(image, cor20_off + 24u, sn_rva);
        put_u32(image, cor20_off + 28u, static_cast<uint32_t>(sn_size));

        // Metadata body.
        for (std::size_t i = 0; i < metadata_.size(); ++i) {
            image[metadata_off + i] = metadata_[i];
        }

        // Strong name signature bytes (non-zero unless delayed-sign style).
        if (!options_.zero_strong_name) {
            for (std::size_t i = 0; i < sn_size; ++i) {
                image[sn_off + i] =
                    static_cast<uint8_t>(0xA0u + (i % 40u));
            }
        }

        // Convert metadata-relative recorded offsets to image offsets.
        fixture_.methoddef_name_index_offset += metadata_off;
        fixture_.methoddef_sig_index_offset += metadata_off;
        fixture_.assembly_pk_index_offset += metadata_off;
        fixture_.strings_stream_file_offset += metadata_off;
        fixture_.blob_stream_file_offset += metadata_off;
        fixture_.blob_stream_header_size_field += metadata_off;
        fixture_.tilde_stream_header_offset += metadata_off;
        fixture_.tilde_stream_size_field += metadata_off;
        fixture_.blob_pk_payload_offset += metadata_off;
        fixture_.blob_pk_length_offset += metadata_off;
        fixture_.blob_method_sig_payload_offset += metadata_off;
    }

    static constexpr uint32_t kSubsystemWindowsGui = 2u;
};

}  // namespace test
}  // namespace dotnet_audit
