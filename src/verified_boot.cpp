#include "vboot_verified_boot.hpp"

#include "crypto_internal.hpp"

#include <cstring>
#include <limits>

namespace vboot {

namespace {

uint32_t read_u32(const uint8_t *data) {
	uint32_t value = 0;
	std::memcpy(&value, data, sizeof(value));
	return value;
}

bool add_within(uint64_t offset, uint64_t length, uint64_t limit,
		uint64_t *end = nullptr) {
	if (offset > limit || length > limit - offset)
		return false;
	if (end)
		*end = offset + length;
	return true;
}

bool algorithm_supported(uint32_t algorithm) {
	return algorithm <= 9;
}

bool signature_reserved_zero(const SignatureDescriptor &signature) {
	return signature.reserved0 == 0 && signature.reserved1 == 0 &&
	       signature.reserved2 == 0;
}

bool check_keyblock_structure(ByteView image, const Keyblock &keyblock,
			      Error *error) {
	if (image.size < sizeof(Keyblock)) {
		*error = Error::KeyblockTooSmall;
		return false;
	}
	if (std::memcmp(keyblock.magic, "CHROMEOS", kKeyblockMagicSize) != 0) {
		*error = Error::KeyblockMagic;
		return false;
	}
	if (keyblock.header_version_major != kKeyblockVersionMajor ||
	    keyblock.header_version_minor > kKeyblockVersionMinor) {
		*error = Error::KeyblockVersion;
		return false;
	}
	if (keyblock.keyblock_size < sizeof(Keyblock) ||
	    static_cast<uint64_t>(keyblock.keyblock_size) > image.size) {
		*error = Error::KeyblockSize;
		return false;
	}
	if (keyblock.reserved0 != 0 || keyblock.reserved1 != 0) {
		*error = Error::KeyblockReservedField;
		return false;
	}
	if ((keyblock.keyblock_flags & ~kKeyblockFlagModeMask) != 0) {
		*error = Error::KeyblockFlags;
		return false;
	}
	if (keyblock.data_key.key_offset != sizeof(Keyblock)) {
		*error = Error::DataKeyBounds;
		return false;
	}
	if (keyblock.data_key.key_size == 0) {
		*error = Error::DataKeyBounds;
		return false;
	}
	if (!add_within(sizeof(Keyblock), keyblock.data_key.key_size,
			keyblock.keyblock_size)) {
		*error = Error::DataKeyBounds;
		return false;
	}
	if (keyblock.data_key.key_version >
	    std::numeric_limits<uint16_t>::max()) {
		*error = Error::DataKeyVersionRange;
		return false;
	}
	if (!algorithm_supported(keyblock.data_key.algorithm)) {
		*error = Error::UnsupportedAlgorithm;
		return false;
	}

	const uint64_t key_end =
		static_cast<uint64_t>(sizeof(Keyblock)) + keyblock.data_key.key_size;
	const SignatureDescriptor &hash = keyblock.keyblock_hash;
	uint64_t hash_size = 0;
	if (hash.sig_size != 0) {
		if (hash.sig_size != kRsaSha512DigestSize ||
		    hash.sig_offset != key_end - offsetof(Keyblock, keyblock_hash) ||
		    hash.data_size != key_end || !signature_reserved_zero(hash)) {
			*error = Error::KeyblockHashBounds;
			return false;
		}
		if (!add_within(offsetof(Keyblock, keyblock_hash) + hash.sig_offset,
				hash.sig_size, keyblock.keyblock_size)) {
			*error = Error::KeyblockHashBounds;
			return false;
		}
		hash_size = hash.sig_size;
	} else if (hash.sig_offset != 0 || hash.data_size != 0 ||
		   !signature_reserved_zero(hash)) {
		*error = Error::KeyblockHashBounds;
		return false;
	}

	const SignatureDescriptor &signature = keyblock.keyblock_signature;
	if (signature.sig_size == 0 ||
	    signature.sig_offset !=
		    key_end + hash_size - offsetof(Keyblock, keyblock_signature) ||
	    signature.data_size != key_end ||
	    !signature_reserved_zero(signature)) {
		*error = Error::KeyblockSignatureCoverage;
		return false;
	}
	if (!add_within(offsetof(Keyblock, keyblock_signature) +
				signature.sig_offset,
			signature.sig_size, keyblock.keyblock_size)) {
		*error = Error::KeyblockSignatureBounds;
		return false;
	}

	return true;
}

bool check_preamble_structure(uint64_t preamble_offset,
			      const FirmwarePreamble &preamble,
			      uint64_t remaining, Error *error) {
	if (remaining < sizeof(FirmwarePreamble)) {
		*error = Error::PreambleTooSmall;
		return false;
	}
	if (preamble.header_version_major != kFirmwarePreambleVersionMajor ||
	    preamble.header_version_minor > kFirmwarePreambleVersionMinor) {
		*error = Error::PreambleVersion;
		return false;
	}
	if (preamble.preamble_size < sizeof(FirmwarePreamble) ||
	    static_cast<uint64_t>(preamble.preamble_size) > remaining) {
		*error = Error::PreambleSize;
		return false;
	}
	if (preamble.reserved0 != 0) {
		*error = Error::PreambleReservedField;
		return false;
	}
	if (preamble.kernel_subkey.key_offset !=
	    sizeof(FirmwarePreamble)) {
		*error = Error::KernelSubkeyBounds;
		return false;
	}
	if (preamble.kernel_subkey.key_size == 0) {
		*error = Error::KernelSubkeyBounds;
		return false;
	}
	if (!add_within(sizeof(FirmwarePreamble),
			preamble.kernel_subkey.key_size, preamble.preamble_size)) {
		*error = Error::KernelSubkeyBounds;
		return false;
	}
	if (!algorithm_supported(preamble.kernel_subkey.algorithm)) {
		*error = Error::UnsupportedAlgorithm;
		return false;
	}

	const uint64_t key_end = static_cast<uint64_t>(sizeof(FirmwarePreamble)) +
				 preamble.kernel_subkey.key_size;
	const SignatureDescriptor &body = preamble.body_signature;
	if (body.sig_size == 0 || body.data_size == 0 ||
	    body.sig_offset !=
		    key_end - offsetof(FirmwarePreamble, body_signature) ||
	    !signature_reserved_zero(body)) {
		*error = Error::BodySignatureBounds;
		return false;
	}
	if (!add_within(offsetof(FirmwarePreamble, body_signature) +
				body.sig_offset,
			body.sig_size, preamble.preamble_size)) {
		*error = Error::BodySignatureBounds;
		return false;
	}

	const uint64_t body_sig_end = key_end + body.sig_size;
	const SignatureDescriptor &signature = preamble.preamble_signature;
	if (signature.sig_size == 0 || signature.data_size != body_sig_end ||
	    signature.sig_offset !=
		    body_sig_end - offsetof(FirmwarePreamble, preamble_signature) ||
	    !signature_reserved_zero(signature)) {
		*error = Error::PreambleSignatureCoverage;
		return false;
	}
	if (!add_within(offsetof(FirmwarePreamble, preamble_signature) +
				signature.sig_offset,
			signature.sig_size, preamble.preamble_size)) {
		*error = Error::PreambleSignatureBounds;
		return false;
	}

	const uint64_t body_start =
		preamble_offset + static_cast<uint64_t>(preamble.preamble_size);
	if (body_start > std::numeric_limits<std::size_t>::max() ||
	    body.data_size > remaining - preamble.preamble_size) {
		*error = Error::BodySignatureCoverage;
		return false;
	}

	return true;
}

VerifyResult failure(Error error, uint32_t persisted_version) {
	VerifyResult result;
	result.error = error;
	result.persisted_version = persisted_version;
	result.version = persisted_version;
	return result;
}

} // namespace

std::string_view error_message(Error error) noexcept {
	switch (error) {
	case Error::Ok:
		return "ok";
	case Error::InvalidArgument:
		return "invalid argument";
	case Error::RootKeyUnavailable:
		return "root key unavailable";
	case Error::KeyblockTooSmall:
		return "keyblock header truncated";
	case Error::KeyblockMagic:
		return "keyblock magic mismatch";
	case Error::KeyblockVersion:
		return "unsupported keyblock header version";
	case Error::KeyblockSize:
		return "keyblock size out of bounds";
	case Error::KeyblockReservedField:
		return "keyblock reserved field is non-zero";
	case Error::KeyblockSignatureBounds:
		return "keyblock signature data out of bounds";
	case Error::KeyblockSignatureCoverage:
		return "keyblock signature coverage is invalid";
	case Error::KeyblockHashBounds:
		return "keyblock hash data out of bounds";
	case Error::KeyblockHashMismatch:
		return "keyblock hash mismatch";
	case Error::DataKeyBounds:
		return "data key out of bounds";
	case Error::DataKeyVersionRange:
		return "data key version outside 16-bit range";
	case Error::UnsupportedAlgorithm:
		return "unsupported signature algorithm";
	case Error::KeyblockFlags:
		return "keyblock flags are invalid";
	case Error::KeyblockSignatureInvalid:
		return "keyblock signature verification failed";
	case Error::PreambleTooSmall:
		return "firmware preamble header truncated";
	case Error::PreambleVersion:
		return "unsupported firmware preamble version";
	case Error::PreambleSize:
		return "firmware preamble size out of bounds";
	case Error::PreambleReservedField:
		return "firmware preamble reserved field is non-zero";
	case Error::PreambleSignatureBounds:
		return "preamble signature data out of bounds";
	case Error::PreambleSignatureCoverage:
		return "preamble signature coverage is invalid";
	case Error::KernelSubkeyBounds:
		return "kernel subkey out of bounds";
	case Error::BodySignatureBounds:
		return "body signature descriptor is invalid";
	case Error::BodySignatureCoverage:
		return "body signature coverage is invalid";
	case Error::PreambleSignatureInvalid:
		return "preamble signature verification failed";
	case Error::BodySignatureInvalid:
		return "body signature verification failed";
	case Error::BootModeNotAllowed:
		return "boot mode is not permitted by keyblock flags";
	case Error::FirmwareVersionRange:
		return "firmware version outside 16-bit range";
	case Error::RollbackDetected:
		return "composite rollback version would decrease";
	}
	return "unknown error";
}

uint32_t compose_version(uint16_t key_version,
			 uint16_t firmware_version) noexcept {
	return (static_cast<uint32_t>(key_version) << 16) |
	       static_cast<uint32_t>(firmware_version);
}

bool boot_mode_allowed(BootMode mode, uint32_t keyblock_flags) noexcept {
	const uint32_t mode_bits = keyblock_flags & kKeyblockFlagModeMask;
	switch (mode) {
	case BootMode::Normal:
		return (mode_bits &
			(kKeyblockFlagDeveloperNormal | kKeyblockFlagNonRecovery)) ==
		       (kKeyblockFlagDeveloperNormal | kKeyblockFlagNonRecovery);
	case BootMode::Developer:
		return (mode_bits &
			(kKeyblockFlagDeveloperMode | kKeyblockFlagNonRecovery)) ==
		       (kKeyblockFlagDeveloperMode | kKeyblockFlagNonRecovery);
	case BootMode::Recovery:
		return (mode_bits & kKeyblockFlagRecovery) != 0;
	}
	return false;
}

ImageVerifier::ImageVerifier(RootKeyProvider root_key_provider,
			     SignatureVerifier signature_verifier)
	: root_key_provider_(std::move(root_key_provider)),
	  signature_verifier_(std::move(signature_verifier)) {}

VerifyResult ImageVerifier::verify(const std::vector<uint8_t> &image,
				   BootMode mode,
				   uint32_t persisted_version) const {
	return verify(ByteView(image), mode, persisted_version);
}

VerifyResult ImageVerifier::verify(ByteView image, BootMode mode,
				   uint32_t persisted_version) const {
	if (image.data == nullptr)
		return failure(Error::InvalidArgument, persisted_version);
	if (image.size < sizeof(Keyblock))
		return failure(Error::KeyblockTooSmall, persisted_version);
	if (!root_key_provider_)
		return failure(Error::RootKeyUnavailable, persisted_version);

	Keyblock keyblock{};
	std::memcpy(&keyblock, image.data, sizeof(keyblock));
	Error error = Error::Ok;
	if (!check_keyblock_structure(image, keyblock, &error))
		return failure(error, persisted_version);

	const uint8_t *signed_keyblock = image.data;
	const std::size_t signed_keyblock_size = keyblock.keyblock_signature.data_size;
	const uint8_t *keyblock_signature =
		image.data + offsetof(Keyblock, keyblock_signature) +
		keyblock.keyblock_signature.sig_offset;
	ByteView keyblock_signature_view(keyblock_signature,
					 keyblock.keyblock_signature.sig_size);

	if (keyblock.keyblock_hash.sig_size != 0) {
		std::vector<uint8_t> digest;
		if (!internal::compute_sha512(
			    ByteView(signed_keyblock, signed_keyblock_size), digest))
			return failure(Error::KeyblockHashMismatch,
				       persisted_version);
		const uint8_t *hash_data =
			image.data + offsetof(Keyblock, keyblock_hash) +
			keyblock.keyblock_hash.sig_offset;
		if (!internal::constant_time_equal(
			    ByteView(digest), ByteView(hash_data,
						 keyblock.keyblock_hash.sig_size)))
			return failure(Error::KeyblockHashMismatch,
				       persisted_version);
	}

	PublicKey root_key;
	if (!root_key_provider_(root_key) || root_key.bytes.empty() ||
	    !algorithm_supported(root_key.algorithm))
		return failure(Error::RootKeyUnavailable, persisted_version);

	const SignatureVerifier &verifier = signature_verifier_;
	auto verify_signature = [&](const PublicKey &key, ByteView data,
				   ByteView signature) {
		if (verifier)
			return verifier(key, data, signature);
		return verify_rsa_pkcs1_v15(key, data, signature);
	};

	if (!verify_signature(root_key,
			      ByteView(signed_keyblock, signed_keyblock_size),
			      keyblock_signature_view))
		return failure(Error::KeyblockSignatureInvalid,
			       persisted_version);

	const uint64_t preamble_offset = keyblock.keyblock_size;
	const FirmwarePreamble *preamble_header =
		reinterpret_cast<const FirmwarePreamble *>(image.data +
							   preamble_offset);
	FirmwarePreamble preamble{};
	std::memcpy(&preamble, preamble_header, sizeof(preamble));
	const uint64_t remaining = image.size - preamble_offset;
	if (!check_preamble_structure(preamble_offset, preamble, remaining,
				      &error))
		return failure(error, persisted_version);

	PublicKey data_key;
	data_key.algorithm = keyblock.data_key.algorithm;
	data_key.key_version = keyblock.data_key.key_version;
	const uint8_t *data_key_bytes =
		image.data + offsetof(Keyblock, data_key) +
		keyblock.data_key.key_offset;
	data_key.bytes.assign(data_key_bytes,
			      data_key_bytes + keyblock.data_key.key_size);

	const uint8_t *preamble_bytes = image.data + preamble_offset;
	const uint8_t *preamble_signature_bytes =
		preamble_bytes + offsetof(FirmwarePreamble, preamble_signature) +
		preamble.preamble_signature.sig_offset;
	const uint8_t *body_signature_bytes =
		preamble_bytes + offsetof(FirmwarePreamble, body_signature) +
		preamble.body_signature.sig_offset;

	if (!verify_signature(
		    data_key,
		    ByteView(preamble_bytes, preamble.preamble_signature.data_size),
		    ByteView(preamble_signature_bytes,
			     preamble.preamble_signature.sig_size)))
		return failure(Error::PreambleSignatureInvalid,
			       persisted_version);

	const uint64_t body_offset =
		preamble_offset + static_cast<uint64_t>(preamble.preamble_size);
	const uint8_t *body_bytes = image.data + body_offset;
	if (!verify_signature(
		    data_key, ByteView(body_bytes, preamble.body_signature.data_size),
		    ByteView(body_signature_bytes,
			     preamble.body_signature.sig_size)))
		return failure(Error::BodySignatureInvalid, persisted_version);

	if (!boot_mode_allowed(mode, keyblock.keyblock_flags))
		return failure(Error::BootModeNotAllowed, persisted_version);
	if (preamble.firmware_version > std::numeric_limits<uint16_t>::max())
		return failure(Error::FirmwareVersionRange, persisted_version);

	const uint32_t new_version =
		compose_version(static_cast<uint16_t>(keyblock.data_key.key_version),
				static_cast<uint16_t>(preamble.firmware_version));
	if (new_version < persisted_version)
		return failure(Error::RollbackDetected, persisted_version);

	VerifyResult result;
	result.error = Error::Ok;
	result.persisted_version = persisted_version;
	result.version = new_version;
	result.key_version = keyblock.data_key.key_version;
	result.firmware_version = preamble.firmware_version;
	result.keyblock_flags = keyblock.keyblock_flags;
	result.version_changed = new_version != persisted_version;
	result.body = ByteView(body_bytes, preamble.body_signature.data_size);
	return result;
}

VerifyResult verify_image(ByteView image, BootMode mode,
			  uint32_t persisted_version,
			  RootKeyProvider root_key_provider,
			  SignatureVerifier signature_verifier) {
	return ImageVerifier(std::move(root_key_provider),
			     std::move(signature_verifier))
		.verify(image, mode, persisted_version);
}

VerifyResult verify_image(const std::vector<uint8_t> &image, BootMode mode,
			  uint32_t persisted_version,
			  RootKeyProvider root_key_provider,
			  SignatureVerifier signature_verifier) {
	return verify_image(ByteView(image), mode, persisted_version,
			    std::move(root_key_provider),
			    std::move(signature_verifier));
}

} // namespace vboot
