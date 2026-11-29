#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "pcapng_audit/pcapng_audit.hpp"
#include "pcapng_audit/sha256.hpp"

namespace {

using pcapng_audit::AuditError;
using pcapng_audit::AuditReport;

// ---------------------------------------------------------------------------
// Minimal test harness (no third-party dependency).
// ---------------------------------------------------------------------------

struct TestRegistry {
    struct Case {
        std::string name;
        std::function<void()> fn;
    };
    std::vector<Case> cases;
    int failures = 0;
};

TestRegistry& registry() {
    static TestRegistry instance;
    return instance;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().cases.push_back({name, std::move(fn)});
    }
};

#define TEST_CASE(name)                                                  \
    static void name();                                                  \
    static Registrar registrar_##name(#name, name);                      \
    static void name()

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            throw std::runtime_error(std::string("CHECK failed: ") +     \
                                     #cond + " (" + __FILE__ + ":" +     \
                                     std::to_string(__LINE__) + ")");    \
        }                                                                \
    } while (0)

// ---------------------------------------------------------------------------
// Little/big-endian PCAPNG stream builder.
// ---------------------------------------------------------------------------

class Builder {
public:
    explicit Builder(bool big_endian = false) : big_endian_(big_endian) {}

    static size_t align4(size_t value) { return (value + 3u) & ~size_t{3}; }

    void u8(uint8_t value) { body_.push_back(value); }

    void u16(uint16_t value) {
        put(static_cast<uint32_t>(value), 2);
    }

    void u32(uint32_t value) {
        put(value, 4);
    }

    void u64(uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            const int shift = big_endian_ ? (56 - i * 8) : (i * 8);
            body_.push_back(static_cast<uint8_t>(value >> shift));
        }
    }

    void bytes(const std::vector<uint8_t>& data) {
        body_.insert(body_.end(), data.begin(), data.end());
    }

    void pad_to_aligned(size_t start) {
        const size_t extra = (body_.size() - start) % 4u;
        if (extra != 0u) {
            for (size_t i = 0; i < 4u - extra; ++i) {
                body_.push_back(0u);
            }
        }
    }

    // Appends an already-built block body (without type/length framing)
    // and adds the leading/trailing Block Total Length fields.
    void block(uint32_t type, const std::vector<uint8_t>& block_body) {
        const uint32_t total = static_cast<uint32_t>(
            8u + block_body.size() + 4u);
        u32(type);
        u32(total);
        bytes(block_body);
        u32(total);
    }

    void option(uint16_t code, const std::vector<uint8_t>& value) {
        u16(code);
        u16(static_cast<uint16_t>(value.size()));
        bytes(value);
        const size_t extra = value.size() % 4u;
        for (size_t i = 0; i < (extra == 0u ? 0u : 4u - extra); ++i) {
            body_.push_back(0u);
        }
    }

    void end_of_options() {
        u16(0u);
        u16(0u);
    }

    void shb(uint64_t section_length, bool with_comment = false) {
        const size_t mark = body_.size();
        u32(0x1A2B3C4Du);  // Byte-Order Magic (endian-coded below)
        u16(1u);          // Major
        u16(0u);          // Minor
        u64(section_length);
        if (with_comment) {
            option(1u, {'s', 'e', 'c'});
        }
        end_of_options();
        emit_block(pcapng_audit::kBlockTypeShb, mark);
    }

    void idb(uint32_t snap_len,
             const std::vector<uint8_t>& tsresol = {},
             bool add_end = true) {
        const size_t mark = body_.size();
        u16(1u);  // Link Type: Ethernet
        u16(0u);  // Reserved
        u32(snap_len);
        if (!tsresol.empty()) {
            option(9u, tsresol);  // if_tsresol
        }
        if (add_end) {
            end_of_options();
        }
        emit_block(pcapng_audit::kBlockTypeIdb, mark);
    }

    void epb(uint32_t interface_id,
             const std::vector<uint8_t>& packet,
             uint32_t original_len,
             bool attach_sha256_hash = false,
             const std::vector<uint8_t>* hash_override = nullptr) {
        const size_t mark = body_.size();
        u32(interface_id);
        u32(static_cast<uint32_t>(packet.size()));
        u32(original_len);
        bytes(packet);
        const size_t extra = packet.size() % 4u;
        for (size_t i = 0; i < (extra == 0u ? 0u : 4u - extra); ++i) {
            body_.push_back(0u);
        }
        if (attach_sha256_hash || hash_override != nullptr) {
            std::vector<uint8_t> hash_value;
            if (hash_override != nullptr) {
                hash_value = *hash_override;
            } else {
                uint8_t digest[32];
                pcapng_audit::Sha256::hash(
                    packet.empty() ? nullptr : packet.data(),
                    packet.size(), digest);
                hash_value.push_back(0x04u);
                hash_value.insert(hash_value.end(), digest, digest + 32);
            }
            option(3u, hash_value);  // epb_hash
        }
        end_of_options();
        emit_block(pcapng_audit::kBlockTypeEpb, mark);
    }

    void isb(uint32_t interface_id) {
        const size_t mark = body_.size();
        u32(interface_id);
        u64(123456789ull);
        end_of_options();
        emit_block(pcapng_audit::kBlockTypeIsb, mark);
    }

    void nrb() {
        const size_t mark = body_.size();
        // One DNS name record (type 1, value "abc") plus nrb_record_end.
        u16(1u);
        u16(4u);
        bytes({'a', 'b', 'c', 0u});
        u16(0u);
        u16(0u);
        end_of_options();
        emit_block(pcapng_audit::kBlockTypeNrb, mark);
    }

    const std::vector<uint8_t>& data() const { return body_; }

    // Mutable access for mutation tests.
    std::vector<uint8_t>& mutable_data() { return body_; }

    size_t size() const { return body_.size(); }

    // Returns the absolute offset of the n-th block's leading length field.
    size_t block_offset(size_t index) const {
        size_t cursor = 0;
        for (size_t i = 0; i < index; ++i) {
            uint32_t total = static_cast<uint32_t>(body_[cursor]) |
                             (static_cast<uint32_t>(body_[cursor + 1]) << 8) |
                             (static_cast<uint32_t>(body_[cursor + 2]) << 16) |
                             (static_cast<uint32_t>(body_[cursor + 3]) << 24);
            cursor += total;
        }
        return cursor;
    }

private:
    void put(uint32_t value, int width) {
        for (int i = 0; i < width; ++i) {
            const int shift = big_endian_
                                  ? ((width - 1 - i) * 8)
                                  : (i * 8);
            body_.push_back(static_cast<uint8_t>(value >> shift));
        }
    }

    void emit_block(uint32_t type, size_t body_start) {
        const size_t body_length = body_.size() - body_start;
        const uint32_t total =
            static_cast<uint32_t>(8u + body_length + 4u);
        std::vector<uint8_t> block_body(
            body_.begin() + static_cast<std::ptrdiff_t>(body_start),
            body_.end());
        body_.resize(body_start);
        u32(type);
        u32(total);
        bytes(block_body);
        u32(total);
    }

    bool big_endian_;
    std::vector<uint8_t> body_;
};

AuditReport run(const std::vector<uint8_t>& bytes) {
    return pcapng_audit::audit(bytes.data(), bytes.size());
}

std::vector<uint8_t> packet_a() {
    return {0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01, 0x02};
}

std::vector<uint8_t> packet_b() {
    return {0xCA, 0xFE, 0xBA, 0xBE, 0x10, 0x20, 0x30, 0x40, 0x50};
}

}  // namespace

#include "test_cases.inc"

int main() {
    size_t failures = 0;
    for (const auto& test : registry().cases) {
        try {
            test.fn();
            std::cout << "[ PASS ] " << test.name << '\n';
        } catch (const std::exception& ex) {
            ++failures;
            std::cout << "[ FAIL ] " << test.name << ": " << ex.what()
                      << '\n';
        }
    }
    const size_t passed = registry().cases.size() - failures;
    std::cout << passed << '/' << registry().cases.size()
              << " test cases passed\n";
    return failures == 0u ? 0 : 1;
}
