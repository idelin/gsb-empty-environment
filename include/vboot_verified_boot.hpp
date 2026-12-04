#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace vboot {

inline constexpr std::size_t kKeyblockMagicSize = 8;
inline constexpr std::size_t kSignatureDescriptorSize = 24;
inline constexpr std::size_t kPackedKeySize = 16;
inline constexpr std::size_t kKeyblockHeaderSize = 96;
inline constexpr std::size_t kFirmwarePreambleSize = 88;
inline constexpr std::size_t kRsaSha512DigestSize = 64;

inline constexpr uint32_t kKeyblockVersionMajor = 2;
inline constexpr uint32_t kKeyblockVersionMinor = 1;
inline constexpr uint32_t kFirmwarePreambleVersionMajor = 2;
inline constexpr uint32_t kFirmwarePreambleVersionMinor = 1;

inline constexpr uint32_t kKeyblockFlagDeveloperNormal = 0x00000001u;
inline constexpr uint32_t kKeyblockFlagDeveloperMode = 0x00000002u;
inline constexpr uint32_t kKeyblockFlagNonRecovery = 0x00000004u;
inline constexpr uint32_t kKeyblockFlagRecovery = 0x00000008u;
inline constexpr uint32_t kKeyblockFlagModeMask = 0x0000000fu;

enum class BootMode : uint8_t {
	Normal = 0,
	Developer = 1,
	Recovery = 2,
};

enum class Error : uint32_t {
	Ok = 0,
	InvalidArgument,
	RootKeyUnavailable,
	KeyblockTooSmall,
	KeyblockMagic,
	KeyblockVersion,
	KeyblockSize,
	KeyblockReservedField,
	KeyblockSignatureBounds,
	KeyblockSignatureCoverage,
	KeyblockHashBounds,
	KeyblockHashMismatch,
	DataKeyBounds,
	DataKeyVersionRange,
	UnsupportedAlgorithm,
	KeyblockFlags,
	KeyblockSignatureInvalid,
	PreambleTooSmall,
	PreambleVersion,
	PreambleSize,
	PreambleReservedField,
	PreambleSignatureBounds,
	PreambleSignatureCoverage,
	KernelSubkeyBounds,
	BodySignatureBounds,
	BodySignatureCoverage,
	PreambleSignatureInvalid,
	BodySignatureInvalid,
	BootModeNotAllowed,
	FirmwareVersionRange,
	RollbackDetected,
};

std::string_view error_message(Error error) noexcept;

struct ByteView {
	const uint8_t *data = nullptr;
	std::size_t size = 0;

	ByteView() = default;
	ByteView(const uint8_t *bytes, std::size_t length) : data(bytes), size(length) {}
	explicit ByteView(const std::vector<uint8_t> &bytes)
		: data(bytes.data()), size(bytes.size()) {}

	[[nodiscard]] bool empty() const noexcept { return size == 0; }
	[[nodiscard]] const uint8_t *begin() const noexcept { return data; }
	[[nodiscard]] const uint8_t *end() const noexcept {
		return data == nullptr ? nullptr : data + size;
	}
};

struct PublicKey {
	uint32_t algorithm = 0;
	uint32_t key_version = 0;
	std::vector<uint8_t> bytes;
};

using RootKeyProvider = std::function<bool(PublicKey &)>;
using SignatureVerifier =
	std::function<bool(const PublicKey &, ByteView, ByteView)>;

#pragma pack(push, 1)
struct SignatureDescriptor {
	uint32_t sig_offset;
	uint32_t reserved0;
	uint32_t sig_size;
	uint32_t reserved1;
	uint32_t data_size;
	uint32_t reserved2;
};

struct PackedKey {
	uint32_t key_offset;
	uint32_t key_size;
	uint32_t algorithm;
	uint32_t key_version;
};

struct Keyblock {
	uint8_t magic[kKeyblockMagicSize];
	uint32_t header_version_major;
	uint32_t header_version_minor;
	uint32_t keyblock_size;
	uint32_t reserved0;
	SignatureDescriptor keyblock_signature;
	SignatureDescriptor keyblock_hash;
	uint32_t keyblock_flags;
	uint32_t reserved1;
	PackedKey data_key;
};

struct FirmwarePreamble {
	uint32_t preamble_size;
	uint32_t reserved0;
	SignatureDescriptor preamble_signature;
	uint32_t header_version_major;
	uint32_t header_version_minor;
	uint32_t firmware_version;
	PackedKey kernel_subkey;
	SignatureDescriptor body_signature;
	uint32_t flags;
};
#pragma pack(pop)

static_assert(sizeof(SignatureDescriptor) == kSignatureDescriptorSize,
	      "vboot2 signature descriptor layout mismatch");
static_assert(sizeof(PackedKey) == kPackedKeySize,
	      "vboot2 packed key layout mismatch");
static_assert(sizeof(Keyblock) == kKeyblockHeaderSize,
	      "vboot2 keyblock layout mismatch");
static_assert(sizeof(FirmwarePreamble) == kFirmwarePreambleSize,
	      "vboot2 firmware preamble layout mismatch");
static_assert(offsetof(Keyblock, header_version_major) == 8,
	      "vboot2 keyblock version offset mismatch");
static_assert(offsetof(Keyblock, keyblock_size) == 16,
	      "vboot2 keyblock size offset mismatch");
static_assert(offsetof(Keyblock, keyblock_signature) == 24,
	      "vboot2 keyblock signature offset mismatch");
static_assert(offsetof(Keyblock, keyblock_hash) == 48,
	      "vboot2 keyblock hash offset mismatch");
static_assert(offsetof(Keyblock, keyblock_flags) == 72,
	      "vboot2 keyblock flags offset mismatch");
static_assert(offsetof(Keyblock, data_key) == 80,
	      "vboot2 keyblock data key offset mismatch");
static_assert(offsetof(FirmwarePreamble, preamble_signature) == 8,
	      "vboot2 preamble signature offset mismatch");
static_assert(offsetof(FirmwarePreamble, header_version_major) == 32,
	      "vboot2 preamble version offset mismatch");
static_assert(offsetof(FirmwarePreamble, firmware_version) == 40,
	      "vboot2 preamble firmware version offset mismatch");
static_assert(offsetof(FirmwarePreamble, kernel_subkey) == 44,
	      "vboot2 preamble kernel subkey offset mismatch");
static_assert(offsetof(FirmwarePreamble, body_signature) == 60,
	      "vboot2 preamble body signature offset mismatch");
static_assert(offsetof(FirmwarePreamble, flags) == 84,
	      "vboot2 preamble flags offset mismatch");

struct VerifyResult {
	Error error = Error::InvalidArgument;
	uint32_t persisted_version = 0;
	uint32_t version = 0;
	uint32_t key_version = 0;
	uint32_t firmware_version = 0;
	uint32_t keyblock_flags = 0;
	bool version_changed = false;
	ByteView body;

	[[nodiscard]] bool ok() const noexcept { return error == Error::Ok; }
	explicit operator bool() const noexcept { return ok(); }
};

uint32_t compose_version(uint16_t key_version, uint16_t firmware_version) noexcept;
bool boot_mode_allowed(BootMode mode, uint32_t keyblock_flags) noexcept;

bool verify_rsa_pkcs1_v15(const PublicKey &key, ByteView signed_data,
			  ByteView signature, std::string *reason = nullptr);

class ImageVerifier {
public:
	explicit ImageVerifier(RootKeyProvider root_key_provider,
			       SignatureVerifier signature_verifier = {});

	[[nodiscard]] VerifyResult verify(ByteView image, BootMode mode,
					  uint32_t persisted_version) const;
	[[nodiscard]] VerifyResult verify(const std::vector<uint8_t> &image,
					  BootMode mode,
					  uint32_t persisted_version) const;

private:
	RootKeyProvider root_key_provider_;
	SignatureVerifier signature_verifier_;
};

[[nodiscard]] VerifyResult verify_image(
	ByteView image, BootMode mode, uint32_t persisted_version,
	RootKeyProvider root_key_provider,
	SignatureVerifier signature_verifier = {});

[[nodiscard]] VerifyResult verify_image(
	const std::vector<uint8_t> &image, BootMode mode, uint32_t persisted_version,
	RootKeyProvider root_key_provider,
	SignatureVerifier signature_verifier = {});

} // namespace vboot
