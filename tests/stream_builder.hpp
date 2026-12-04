#pragma once

#include "gsb/java_serialization.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gsb::jser::test {

struct FieldSpec {
    char type_code;
    std::string name;
    std::string type_name;
};

class StreamBuilder {
public:
    StreamBuilder& u8(std::uint8_t value) {
        bytes_.push_back(value);
        return *this;
    }

    StreamBuilder& u16(std::uint16_t value) {
        bytes_.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
        bytes_.push_back(static_cast<std::uint8_t>(value & 0xFF));
        return *this;
    }

    StreamBuilder& u32(std::uint32_t value) {
        for (int shift = 24; shift >= 0; shift -= 8) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
        }
        return *this;
    }

    StreamBuilder& u64(std::uint64_t value) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            bytes_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
        }
        return *this;
    }

    StreamBuilder& raw(const std::vector<std::uint8_t>& value) {
        bytes_.insert(bytes_.end(), value.begin(), value.end());
        return *this;
    }

    StreamBuilder& raw(const std::string& value) {
        bytes_.insert(bytes_.end(), value.data(), value.data() + value.size());
        return *this;
    }

    StreamBuilder& tag(std::uint32_t tag) {
        return u8(static_cast<std::uint8_t>(tag));
    }

    StreamBuilder& utf(const std::string& value) {
        u16(static_cast<std::uint16_t>(value.size()));
        return raw(value);
    }

    StreamBuilder& long_utf(const std::string& value) {
        u64(value.size());
        return raw(value);
    }

    StreamBuilder& magic() {
        u16(STREAM_MAGIC);
        u16(STREAM_VERSION);
        return *this;
    }

    StreamBuilder& write_field(const FieldSpec& field) {
        u8(static_cast<std::uint8_t>(field.type_code));
        utf(field.name);
        if (field.type_code == 'L' || field.type_code == '[') {
            tag(TC_STRING);
            utf(field.type_name);
        }
        return *this;
    }

    StreamBuilder& write_class_desc(
        const std::string& class_name, std::uint64_t serial_uid, std::uint8_t flags,
        const std::vector<FieldSpec>& fields = {}, bool write_null_super = true) {
        tag(TC_CLASSDESC);
        utf(class_name);
        u64(serial_uid);
        u8(flags);
        u16(static_cast<std::uint16_t>(fields.size()));
        for (const FieldSpec& field : fields) {
            write_field(field);
        }
        tag(TC_ENDBLOCKDATA);
        if (write_null_super) {
            tag(TC_NULL);
        }
        return *this;
    }

    StreamBuilder& write_proxy_desc(
        const std::vector<std::string>& interfaces,
        std::uint8_t flags = SC_SERIALIZABLE,
        const std::vector<FieldSpec>& fields = {}) {
        tag(TC_PROXYCLASSDESC);
        u32(static_cast<std::uint32_t>(interfaces.size()));
        for (const std::string& interface_name : interfaces) {
            utf(interface_name);
        }
        u8(flags);
        u16(static_cast<std::uint16_t>(fields.size()));
        for (const FieldSpec& field : fields) {
            write_field(field);
        }
        tag(TC_ENDBLOCKDATA);
        tag(TC_NULL);
        return *this;
    }

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }
    std::vector<std::uint8_t> take() const { return bytes_; }
    std::size_t size() const { return bytes_.size(); }

private:
    std::vector<std::uint8_t> bytes_;
};

inline AuditReport audit_builder(const StreamBuilder& builder,
                                 const AuditConfig& config = AuditConfig{}) {
    return audit_stream(builder.bytes(), config);
}

} // namespace gsb::jser::test
