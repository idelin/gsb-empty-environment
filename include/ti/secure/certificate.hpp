#pragma once

#include "ti/secure/byte_view.hpp"
#include "ti/secure/error.hpp"
#include "ti/secure/result.hpp"
#include "ti/secure/sha512.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ti::secure {

namespace der {
struct Node;
}

class Certificate;

namespace detail {
bool parse_tbs(
    const der::Node& tbs,
    Certificate& certificate,
    ByteView certificate_bytes,
    Error& error);
bool parse_extensions(
    const der::Node& extensions_wrapper,
    Certificate& certificate,
    Error& error);
}  // namespace detail

inline constexpr std::string_view kOidBootInfo = "1.3.6.1.4.1.294.1.1";
inline constexpr std::string_view kOidImageIntegrity = "1.3.6.1.4.1.294.1.2";
inline constexpr std::string_view kOidSoftwareRevision = "1.3.6.1.4.1.294.1.3";
inline constexpr std::string_view kOidDebug = "1.3.6.1.4.1.294.1.8";

enum class ImageType : std::uint32_t {
    Sbl = 0,
    Sysfw = 1,
    BoardCfg = 2,
};

struct BootInfo {
    std::uint32_t core_id = 0;
    std::uint64_t load_address = 0;
    ImageType image_type = ImageType::Sbl;
};

struct ImageIntegrity {
    std::uint64_t image_length = 0;
    Sha512Digest digest{};
};

struct DebugExtension {
    std::vector<std::uint8_t> uid;
    std::uint32_t level = 0;
};

enum class DebugPermission : std::uint32_t {
    Jtag = 1u << 0,
    Trace = 1u << 1,
    Memory = 1u << 2,
    Secure = 1u << 3,
};

inline constexpr std::uint32_t kDebugAllowedMask = 0x0000000Fu;

struct SignatureVerificationInput {
    ByteView subject_public_key_info;
    ByteView tbs_certificate;
    ByteView signature;
    std::uint8_t signature_unused_bits = 0;
    std::string_view signature_algorithm_oid;
};

using SignatureVerifier = std::function<bool(const SignatureVerificationInput&)>;

class Certificate {
public:
    [[nodiscard]] bool has_boot_info() const noexcept { return has_boot_info_; }
    [[nodiscard]] bool has_image_integrity() const noexcept { return has_image_integrity_; }
    [[nodiscard]] bool has_software_revision() const noexcept {
        return has_software_revision_;
    }
    [[nodiscard]] bool has_debug_extension() const noexcept { return has_debug_extension_; }

    [[nodiscard]] ByteView tbs_certificate() const noexcept;
    [[nodiscard]] ByteView subject_public_key_info() const noexcept;
    [[nodiscard]] ByteView signature() const noexcept;

    std::uint32_t version = 0;
    std::uint64_t serial_number = 0;
    BootInfo boot_info{};
    ImageIntegrity image_integrity{};
    std::uint32_t software_revision = 0;
    DebugExtension debug_extension{};
    Sha512Digest public_key_hash{};
    std::string signature_algorithm_oid;
    std::uint8_t signature_unused_bits = 0;

private:
    friend Result<Certificate> parse_certificate(ByteView input);
    friend bool detail::parse_tbs(
        const der::Node& tbs,
        Certificate& certificate,
        ByteView certificate_bytes,
        Error& error);
    friend bool detail::parse_extensions(
        const der::Node& extensions_wrapper,
        Certificate& certificate,
        Error& error);

    std::vector<std::uint8_t> der_;
    std::size_t tbs_offset_ = 0;
    std::size_t tbs_size_ = 0;
    std::size_t spki_offset_ = 0;
    std::size_t spki_size_ = 0;
    std::size_t signature_offset_ = 0;
    std::size_t signature_size_ = 0;

    bool has_boot_info_ = false;
    bool has_image_integrity_ = false;
    bool has_software_revision_ = false;
    bool has_debug_extension_ = false;
};

Result<Certificate> parse_certificate(ByteView input);

bool constant_time_equal(ByteView left, ByteView right);

}  // namespace ti::secure
