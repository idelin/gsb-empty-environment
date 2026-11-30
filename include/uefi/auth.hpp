#ifndef UEFI_AUTH_AUTH_HPP
#define UEFI_AUTH_AUTH_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace uefi {
namespace auth {

using Bytes = std::vector<std::uint8_t>;
using Sha256Digest = std::array<std::uint8_t, 32>;

inline constexpr std::uint32_t kEfiVariableNonVolatile = 0x00000001U;
inline constexpr std::uint32_t kEfiVariableBootServiceAccess = 0x00000002U;
inline constexpr std::uint32_t kEfiVariableRuntimeAccess = 0x00000004U;
inline constexpr std::uint32_t kEfiVariableHardwareErrorRecord = 0x00000008U;
inline constexpr std::uint32_t kEfiVariableAuthenticatedWriteAccess = 0x00000010U;
inline constexpr std::uint32_t kEfiVariableTimeBasedAuthenticatedWriteAccess = 0x00000020U;
inline constexpr std::uint32_t kEfiVariableAppendWrite = 0x00000040U;
inline constexpr std::uint32_t kEfiVariableEnhancedAuthenticatedAccess = 0x00000080U;

struct ByteView {
    const std::uint8_t* bytes = nullptr;
    std::size_t size = 0;

    constexpr ByteView() noexcept = default;
    constexpr ByteView(const std::uint8_t* data, std::size_t length) noexcept
        : bytes(data), size(length) {}

    template <std::size_t N>
    constexpr explicit ByteView(const std::array<std::uint8_t, N>& value) noexcept
        : bytes(value.data()), size(N) {}

    explicit ByteView(const Bytes& value) noexcept
        : bytes(value.data()), size(value.size()) {}

    explicit ByteView(std::string_view value) noexcept
        : bytes(reinterpret_cast<const std::uint8_t*>(value.data())), size(value.size()) {}

    [[nodiscard]] constexpr bool empty() const noexcept { return size == 0U; }

    [[nodiscard]] constexpr ByteView first(std::size_t count) const noexcept {
        return ByteView(bytes, count < size ? count : size);
    }

    [[nodiscard]] constexpr ByteView subview(std::size_t offset, std::size_t count = std::string_view::npos) const noexcept {
        if (offset > size) {
            return ByteView();
        }
        const std::size_t available = size - offset;
        const std::size_t actual = count < available ? count : available;
        return ByteView(bytes == nullptr ? nullptr : bytes + offset, actual);
    }
};

struct Guid {
    std::array<std::uint8_t, 16> bytes{};

    friend constexpr bool operator==(const Guid& lhs, const Guid& rhs) noexcept {
        return lhs.bytes == rhs.bytes;
    }
    friend constexpr bool operator!=(const Guid& lhs, const Guid& rhs) noexcept {
        return !(lhs == rhs);
    }
};

inline constexpr Guid kGlobalVariableGuid{{
    0x61U, 0xdfU, 0xe4U, 0x8bU, 0xcaU, 0x93U, 0xd2U, 0x11U,
    0xaaU, 0x0dU, 0x00U, 0xe0U, 0x98U, 0x03U, 0x2bU, 0x8cU,
}};

inline constexpr Guid kImageSecurityDatabaseGuid{{
    0xcbU, 0xb2U, 0x19U, 0xd7U, 0x3aU, 0x3dU, 0x96U, 0x45U,
    0xa3U, 0xbcU, 0xdaU, 0xd0U, 0x0eU, 0x67U, 0x65U, 0x6fU,
}};

inline constexpr Guid kEfiCertPkcs7Guid{{
    0x9dU, 0xd2U, 0xafU, 0x4aU, 0xdfU, 0x68U, 0xeeU, 0x49U,
    0x8aU, 0xa9U, 0x34U, 0x7dU, 0x37U, 0x56U, 0x65U, 0xa7U,
}};

inline constexpr Guid kEfiCertSha256Guid{{
    0x26U, 0x16U, 0xc4U, 0xc1U, 0x4cU, 0x50U, 0x92U, 0x40U,
    0xacU, 0xa9U, 0x41U, 0xf9U, 0x36U, 0x93U, 0x43U, 0x28U,
}};

inline constexpr Guid kEfiCertX509Guid{{
    0xa1U, 0x59U, 0xc0U, 0xa5U, 0xe4U, 0x94U, 0xa7U, 0x4aU,
    0x87U, 0xb5U, 0xabU, 0x15U, 0x5cU, 0x2bU, 0xf0U, 0x72U,
}};

inline constexpr Guid kEfiCertX509Sha256Guid{{
    0x92U, 0xa4U, 0xd2U, 0x3bU, 0xc0U, 0x96U, 0x79U, 0x40U,
    0xb4U, 0x20U, 0xfcU, 0xf9U, 0x8eU, 0xf1U, 0x03U, 0xedU,
}};

enum class ErrorCode {
    None = 0,
    Truncated,
    InvalidLength,
    InvalidTime,
    NonCanonicalTime,
    Rollback,
    InvalidGuid,
    InvalidDer,
    IndefiniteLength,
    NonMinimalDer,
    EmbeddedContent,
    InvalidPkcs7,
    InvalidSignatureList,
    UnsupportedSignatureType,
    InvalidSignatureData,
    InvalidVariableName,
    MissingTimeAuthAttribute,
    UnsupportedAttribute,
    AuthorizationDenied,
    VerificationFailed,
    InvalidArgument,
};

[[nodiscard]] const char* error_code_name(ErrorCode code) noexcept;

struct Status {
    ErrorCode code = ErrorCode::None;
    std::string message;

    [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::None; }
};

template <typename T>
struct Result {
    T value{};
    Status status{};

    [[nodiscard]] bool ok() const noexcept { return status.ok(); }
    explicit operator bool() const noexcept { return ok(); }
    [[nodiscard]] const T& operator*() const noexcept { return value; }
    [[nodiscard]] T& operator*() noexcept { return value; }
    [[nodiscard]] const T* operator->() const noexcept { return &value; }
    [[nodiscard]] T* operator->() noexcept { return &value; }
};

struct EfiTime {
    std::uint16_t year = 0;
    std::uint8_t month = 0;
    std::uint8_t day = 0;
    std::uint8_t hour = 0;
    std::uint8_t minute = 0;
    std::uint8_t second = 0;
    std::uint8_t pad1 = 0;
    std::uint32_t nanosecond = 0;
    std::int16_t timezone = 0;
    std::uint8_t daylight = 0;
    std::uint8_t pad2 = 0;

    friend constexpr bool operator==(const EfiTime& lhs, const EfiTime& rhs) noexcept {
        return lhs.year == rhs.year && lhs.month == rhs.month && lhs.day == rhs.day &&
               lhs.hour == rhs.hour && lhs.minute == rhs.minute && lhs.second == rhs.second &&
               lhs.pad1 == rhs.pad1 && lhs.nanosecond == rhs.nanosecond &&
               lhs.timezone == rhs.timezone && lhs.daylight == rhs.daylight &&
               lhs.pad2 == rhs.pad2;
    }
    friend constexpr bool operator!=(const EfiTime& lhs, const EfiTime& rhs) noexcept {
        return !(lhs == rhs);
    }
};

[[nodiscard]] bool is_valid_efi_time(const EfiTime& time) noexcept;
[[nodiscard]] int compare_efi_time(const EfiTime& lhs, const EfiTime& rhs) noexcept;
[[nodiscard]] bool operator<(const EfiTime& lhs, const EfiTime& rhs) noexcept;
[[nodiscard]] bool operator<=(const EfiTime& lhs, const EfiTime& rhs) noexcept;

[[nodiscard]] Result<EfiTime> parse_efi_time(ByteView input);
[[nodiscard]] Result<std::array<std::uint8_t, 16>> serialize_efi_time(const EfiTime& time);

struct AuthDescriptor {
    EfiTime timestamp;
    Guid cert_type;
    ByteView certificate;
    ByteView new_data;
    std::uint32_t auth_info_size = 0;
};

[[nodiscard]] Result<AuthDescriptor> parse_authentication_2(ByteView payload);

struct Pkcs7Info {
    ByteView content_info;
    ByteView signed_data;
    ByteView digest_algorithms;
    ByteView certificates;
    ByteView signer_infos;
    ByteView encap_content_type;
};

[[nodiscard]] Result<Pkcs7Info> parse_pkcs7_content_info(ByteView certificate);

struct SignatureListEntry {
    ByteView bytes;
};

struct SignatureList {
    Guid signature_type;
    ByteView signature_header;
    std::vector<SignatureListEntry> signatures;
};

struct SignatureLists {
    std::vector<SignatureList> lists;
    std::size_t signature_count = 0;
};

[[nodiscard]] Result<SignatureLists> parse_signature_lists(ByteView data);
[[nodiscard]] Result<Bytes> merge_signature_lists(ByteView existing, ByteView additions);

struct X509Sha256Entry {
    Guid hash_type;
    Sha256Digest to_be_signed_hash{};
    EfiTime revocation_time;
};

[[nodiscard]] Result<X509Sha256Entry> parse_x509_sha256_entry(ByteView entry);

struct SignerIdentity {
    Bytes certificate_der;
    Sha256Digest certificate_sha256{};
    bool has_certificate_sha256 = false;
    Sha256Digest tbs_certificate_sha256{};
    bool has_tbs_certificate_sha256 = false;
};

struct SignatureVerification {
    bool valid = false;
    std::vector<SignerIdentity> verified_signers;
    std::string error;
};

struct SignatureVerificationRequest {
    std::string_view variable_name_utf16le;
    Guid vendor_guid;
    std::uint32_t attributes = 0;
    EfiTime timestamp;
    ByteView new_data;
    ByteView signed_data;
    Pkcs7Info pkcs7;
};

using VerifyCallback = std::function<SignatureVerification(const SignatureVerificationRequest&)>;

enum class VariableRole {
    Unknown = 0,
    Pk,
    Kek,
    Db,
    Dbx,
};

[[nodiscard]] const char* variable_role_name(VariableRole role) noexcept;
[[nodiscard]] std::string_view variable_name_utf16le(VariableRole role) noexcept;
[[nodiscard]] Result<VariableRole> classify_variable_name(std::string_view variable_name_utf16le);

[[nodiscard]] Result<Bytes> build_signed_payload(
    std::string_view variable_name_utf16le,
    const Guid& vendor_guid,
    std::uint32_t attributes,
    const EfiTime& timestamp,
    ByteView new_data);

struct AuthorizationInputs {
    VariableRole role = VariableRole::Unknown;
    const std::vector<SignerIdentity>* verified_signers = nullptr;
    ByteView pk_data;
    ByteView kek_data;
    ByteView db_data;
    bool allow_initial_pk_enrollment = false;
};

[[nodiscard]] Result<bool> signer_is_authorized(const AuthorizationInputs& inputs);

struct StoredVariable {
    bool present = false;
    EfiTime timestamp;
    Bytes data;
};

struct AppliedUpdate {
    VariableRole role = VariableRole::Unknown;
    EfiTime timestamp;
    Bytes data;
    bool appended = false;
};

class VariableStore {
public:
    explicit VariableStore(bool allow_initial_pk_enrollment = false);

    [[nodiscard]] bool allow_initial_pk_enrollment() const noexcept;
    void set_allow_initial_pk_enrollment(bool value) noexcept;

    [[nodiscard]] Status seed(VariableRole role, const EfiTime& timestamp, ByteView data);
    [[nodiscard]] Status clear(VariableRole role);
    [[nodiscard]] const StoredVariable& get(VariableRole role) const;

    [[nodiscard]] Result<AppliedUpdate> apply(
        std::string_view variable_name_utf16le,
        const Guid& vendor_guid,
        std::uint32_t attributes,
        ByteView authentication_payload,
        const VerifyCallback& verify);

private:
    static std::size_t index_of(VariableRole role) noexcept;
    static bool is_known_role(VariableRole role) noexcept;

    std::array<StoredVariable, 4> variables_{};
    bool allow_initial_pk_enrollment_ = false;
};

}  // namespace auth
}  // namespace uefi

#endif
