#include "vboot_verified_boot.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char *message) {
	if (condition)
		return;
	++g_failures;
	std::cerr << "FAIL: " << message << '\n';
}

void check_error(const vboot::VerifyResult &result, vboot::Error expected,
		 const char *message) {
	check(result.error == expected, message);
}

template <typename T> T load_struct(const std::vector<uint8_t> &image,
				    std::size_t offset) {
	T value{};
	std::memcpy(&value, image.data() + offset, sizeof(value));
	return value;
}

template <typename T>
void store_struct(std::vector<uint8_t> &image, std::size_t offset,
		  const T &value) {
	std::memcpy(image.data() + offset, &value, sizeof(value));
}

vboot::PublicKey fake_root_key() {
	return vboot::PublicKey{4, 1, {0x31, 0x32, 0x33, 0x34}};
}

vboot::RootKeyProvider fake_root_provider() {
	return [](vboot::PublicKey &key) {
		key = fake_root_key();
		return true;
	};
}

vboot::SignatureVerifier accepting_verifier(int *calls = nullptr) {
	return [calls](const vboot::PublicKey &, vboot::ByteView data,
		       vboot::ByteView signature) {
		if (calls)
			++*calls;
		return !data.empty() && !signature.empty();
	};
}

struct BuiltImage {
	std::vector<uint8_t> bytes;
};

BuiltImage build_image(uint32_t key_version, uint32_t firmware_version,
		       uint32_t keyblock_flags,
		       const std::vector<uint8_t> &body) {
	constexpr std::size_t data_key_size = 16;
	constexpr std::size_t keyblock_signature_size = 16;
	constexpr std::size_t keyblock_size =
		sizeof(vboot::Keyblock) + data_key_size + keyblock_signature_size;
	constexpr std::size_t kernel_key_size = 16;
	constexpr std::size_t body_signature_size = 16;
	constexpr std::size_t preamble_signature_size = 16;
	constexpr std::size_t preamble_signed_size =
		sizeof(vboot::FirmwarePreamble) + kernel_key_size +
		body_signature_size;
	constexpr std::size_t preamble_size =
		preamble_signed_size + preamble_signature_size;
	constexpr std::size_t body_offset = keyblock_size + preamble_size;

	std::vector<uint8_t> image(body_offset + body.size(), 0);

	vboot::Keyblock keyblock{};
	std::memcpy(keyblock.magic, "CHROMEOS", vboot::kKeyblockMagicSize);
	keyblock.header_version_major = vboot::kKeyblockVersionMajor;
	keyblock.header_version_minor = vboot::kKeyblockVersionMinor;
	keyblock.keyblock_size =
		static_cast<uint32_t>(keyblock_size);
	keyblock.keyblock_signature.sig_offset =
		static_cast<uint32_t>(keyblock_size - keyblock_signature_size -
				      offsetof(vboot::Keyblock,
					       keyblock_signature));
	keyblock.keyblock_signature.sig_size =
		static_cast<uint32_t>(keyblock_signature_size);
	keyblock.keyblock_signature.data_size =
		static_cast<uint32_t>(sizeof(vboot::Keyblock) + data_key_size);
	keyblock.keyblock_flags = keyblock_flags;
	keyblock.data_key.key_offset = sizeof(vboot::Keyblock);
	keyblock.data_key.key_size = data_key_size;
	keyblock.data_key.algorithm = 4;
	keyblock.data_key.key_version = key_version;
	store_struct(image, 0, keyblock);

	std::fill(image.begin() + sizeof(vboot::Keyblock),
		  image.begin() + sizeof(vboot::Keyblock) + data_key_size,
		  0x51);
	std::fill(image.begin() + keyblock_size - keyblock_signature_size,
		  image.begin() + keyblock_size, 0xa5);

	vboot::FirmwarePreamble preamble{};
	preamble.preamble_size = static_cast<uint32_t>(preamble_size);
	preamble.header_version_major = vboot::kFirmwarePreambleVersionMajor;
	preamble.header_version_minor = vboot::kFirmwarePreambleVersionMinor;
	preamble.firmware_version = firmware_version;
	preamble.preamble_signature.sig_offset =
		static_cast<uint32_t>(preamble_signed_size -
				      offsetof(vboot::FirmwarePreamble,
					       preamble_signature));
	preamble.preamble_signature.sig_size =
		static_cast<uint32_t>(preamble_signature_size);
	preamble.preamble_signature.data_size =
		static_cast<uint32_t>(preamble_signed_size);
	preamble.kernel_subkey.key_offset = sizeof(vboot::FirmwarePreamble);
	preamble.kernel_subkey.key_size = kernel_key_size;
	preamble.kernel_subkey.algorithm = 4;
	preamble.kernel_subkey.key_version = 1;
	preamble.body_signature.sig_offset =
		static_cast<uint32_t>(sizeof(vboot::FirmwarePreamble) +
				      kernel_key_size -
				      offsetof(vboot::FirmwarePreamble,
					       body_signature));
	preamble.body_signature.sig_size =
		static_cast<uint32_t>(body_signature_size);
	preamble.body_signature.data_size = static_cast<uint32_t>(body.size());
	store_struct(image, keyblock_size, preamble);

	const std::size_t kernel_key_offset =
		keyblock_size + sizeof(vboot::FirmwarePreamble);
	std::fill(image.begin() + kernel_key_offset,
		  image.begin() + kernel_key_offset + kernel_key_size, 0x52);
	const std::size_t body_signature_offset =
		kernel_key_offset + kernel_key_size;
	std::fill(image.begin() + body_signature_offset,
		  image.begin() + body_signature_offset + body_signature_size,
		  0xa6);
	const std::size_t preamble_signature_offset =
		body_signature_offset + body_signature_size;
	std::fill(image.begin() + preamble_signature_offset,
		  image.begin() + preamble_signature_offset +
			  preamble_signature_size,
		  0xa7);
	std::copy(body.begin(), body.end(), image.begin() +
					      static_cast<std::ptrdiff_t>(
						      body_offset));

	return BuiltImage{std::move(image)};
}

vboot::VerifyResult verify_fake(const std::vector<uint8_t> &image,
				vboot::BootMode mode,
				uint32_t persisted_version,
				int *calls = nullptr) {
	return vboot::verify_image(image, mode, persisted_version,
				   fake_root_provider(),
				   accepting_verifier(calls));
}

static const uint8_t kRsaKeyBlob[] = {
	0x20u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xafu, 0xcau,
	0x85u, 0x7bu, 0xcbu, 0x5du, 0x8bu, 0x91u, 0xeeu, 0x07u, 0xa6u, 0x22u,
	0x24u, 0xa1u, 0xafu, 0x8fu, 0x9bu, 0x78u, 0xd3u, 0x63u, 0x33u, 0x28u,
	0x35u, 0x67u, 0x3au, 0x2au, 0x4fu, 0xbdu, 0x99u, 0xafu, 0x02u, 0xcfu,
	0x62u, 0x94u, 0xebu, 0x7fu, 0x51u, 0x8bu, 0x4au, 0xb6u, 0x74u, 0x13u,
	0xbeu, 0x44u, 0xb7u, 0x71u, 0xdfu, 0xf3u, 0x58u, 0xfcu, 0xc9u, 0x6fu,
	0xf9u, 0x57u, 0xeau, 0xe1u, 0x20u, 0xc2u, 0x1au, 0xb7u, 0x61u, 0x26u,
	0x8cu, 0xf6u, 0x88u, 0xb2u, 0x76u, 0xbdu, 0x87u, 0xaau, 0xf5u, 0xf2u,
	0x0du, 0x4cu, 0x25u, 0x0au, 0x38u, 0xf3u, 0x0bu, 0x7cu, 0x48u, 0x82u,
	0x15u, 0x8cu, 0x7cu, 0x4eu, 0xb2u, 0xeeu, 0xf8u, 0x2du, 0xc3u, 0x7au,
	0xcdu, 0xf1u, 0xb2u, 0x17u, 0x52u, 0xa1u, 0x8fu, 0xd9u, 0xf1u, 0xb9u,
	0x5bu, 0x69u, 0x6au, 0x0eu, 0x0eu, 0x90u, 0x29u, 0x18u, 0x46u, 0xc4u,
	0xf5u, 0x02u, 0x2fu, 0xefu, 0x22u, 0x5du, 0x71u, 0x83u, 0x0fu, 0xc2u,
	0xbfu, 0xe5u, 0xb5u, 0x57u, 0xbau, 0xffu, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
	0x01u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
};

static const uint8_t kRsaSignatureSha1[] = {
	0x7eu, 0x40u, 0xbbu, 0x0au, 0x41u, 0xabu, 0x2eu, 0x3du, 0x52u, 0xf0u,
	0xfeu, 0x76u, 0x1eu, 0x02u, 0x5cu, 0xc2u, 0xc0u, 0x0eu, 0xdeu, 0xc0u,
	0x76u, 0xfbu, 0x13u, 0x72u, 0xd4u, 0x1fu, 0x4eu, 0x7du, 0x81u, 0xa6u,
	0x28u, 0xf5u, 0xe7u, 0x4fu, 0x38u, 0xa0u, 0x64u, 0x74u, 0x74u, 0xe1u,
	0x04u, 0xbau, 0x26u, 0xdcu, 0xe9u, 0xfdu, 0x78u, 0x89u, 0x04u, 0xbcu,
	0xd8u, 0x74u, 0xf5u, 0x6bu, 0xd3u, 0x55u, 0x1eu, 0x1bu, 0x3fu, 0x12u,
	0xb8u, 0xc9u, 0xe5u, 0x1fu, 0x80u, 0x1au, 0x4eu, 0x8fu, 0xd2u, 0xc4u,
	0xfbu, 0xf6u, 0x84u, 0xa6u, 0x7du, 0xa8u, 0x1cu, 0x63u, 0xf9u, 0x31u,
	0xe3u, 0x24u, 0x45u, 0xc4u, 0xfeu, 0x04u, 0x6au, 0x87u, 0x85u, 0xffu,
	0x3du, 0x64u, 0x4du, 0x7cu, 0xabu, 0xdeu, 0x87u, 0xcbu, 0xefu, 0x4du,
	0x77u, 0xa0u, 0xbfu, 0x2bu, 0x5du, 0xddu, 0xfau, 0x10u, 0x69u, 0xb2u,
	0xb3u, 0xbdu, 0x9fu, 0xd4u, 0x95u, 0x12u, 0x51u, 0xb5u, 0x1cu, 0x92u,
	0xeeu, 0x0au, 0x6bu, 0x57u, 0x41u, 0x54u, 0xefu, 0x2eu,
};

static const uint8_t kRsaSignatureSha256[] = {
	0x68u, 0x53u, 0xe2u, 0xe9u, 0x12u, 0x69u, 0xeeu, 0xd5u, 0x48u, 0x91u,
	0x56u, 0x44u, 0xbbu, 0xa3u, 0x31u, 0x3cu, 0x0bu, 0x4bu, 0x99u, 0x88u,
	0x90u, 0xf2u, 0xe6u, 0x18u, 0x82u, 0x10u, 0x7bu, 0xddu, 0x9du, 0x55u,
	0x5au, 0x45u, 0x9eu, 0xebu, 0xa6u, 0x35u, 0x6au, 0x76u, 0xf8u, 0x7au,
	0x5du, 0xb0u, 0x60u, 0xd4u, 0x7fu, 0xf1u, 0xe2u, 0xd3u, 0x5eu, 0xdbu,
	0x74u, 0xf4u, 0x53u, 0x14u, 0xa5u, 0x1eu, 0xc8u, 0xa9u, 0x16u, 0x13u,
	0x9au, 0x6au, 0x8cu, 0x40u, 0xbau, 0x06u, 0x14u, 0xf8u, 0xb0u, 0x37u,
	0xc4u, 0xbeu, 0xa9u, 0xddu, 0x39u, 0xd0u, 0x25u, 0xbfu, 0x89u, 0x35u,
	0x5eu, 0xacu, 0x7bu, 0x9du, 0x9au, 0x7eu, 0xcbu, 0x54u, 0xb2u, 0xbcu,
	0x1au, 0xd2u, 0xc9u, 0xcfu, 0x89u, 0xb0u, 0x15u, 0x3cu, 0xa6u, 0x58u,
	0x01u, 0x04u, 0x78u, 0x89u, 0x1au, 0xe6u, 0x3bu, 0x10u, 0xddu, 0xcdu,
	0x93u, 0xbbu, 0xb7u, 0x5au, 0x7eu, 0x37u, 0x3bu, 0xe6u, 0x78u, 0xbcu,
	0xc6u, 0xa1u, 0x73u, 0x19u, 0x55u, 0x33u, 0x32u, 0x67u,
};

static const uint8_t kRsaSignatureSha512[] = {
	0x84u, 0xe5u, 0xc0u, 0x01u, 0xaeu, 0x55u, 0xf8u, 0xd7u, 0xd3u, 0xe1u,
	0x5cu, 0x46u, 0x53u, 0x51u, 0x51u, 0x8au, 0xabu, 0xf7u, 0x87u, 0x7du,
	0x05u, 0x78u, 0xd9u, 0xc0u, 0x20u, 0xfau, 0x00u, 0x77u, 0x6fu, 0x9eu,
	0xdbu, 0xf9u, 0x3bu, 0x7eu, 0xe3u, 0xeeu, 0x88u, 0x0du, 0xd1u, 0x13u,
	0x11u, 0x13u, 0x30u, 0x59u, 0x17u, 0x12u, 0x3au, 0x80u, 0x10u, 0x29u,
	0x2eu, 0xc5u, 0xc7u, 0xc6u, 0x4au, 0xd0u, 0x1cu, 0x12u, 0x84u, 0x93u,
	0x58u, 0x9du, 0x2au, 0x6du, 0x1bu, 0x76u, 0x1au, 0xadu, 0x61u, 0x2fu,
	0x7fu, 0x01u, 0xe1u, 0x88u, 0x9eu, 0x37u, 0x04u, 0x33u, 0xadu, 0xfau,
	0xeeu, 0x11u, 0x4cu, 0x99u, 0x26u, 0x44u, 0xd1u, 0x6au, 0x59u, 0x5bu,
	0xccu, 0x89u, 0xddu, 0xf7u, 0x1au, 0xc1u, 0xadu, 0x60u, 0x3du, 0x74u,
	0xa9u, 0x12u, 0x20u, 0x70u, 0x34u, 0x35u, 0xc3u, 0xa4u, 0xccu, 0x07u,
	0xf6u, 0x84u, 0x11u, 0x74u, 0xedu, 0xffu, 0x27u, 0xbeu, 0x86u, 0xe2u,
	0x65u, 0x0eu, 0x37u, 0x63u, 0xc4u, 0x09u, 0xaau, 0x14u,
};

void test_rsa_vectors() {
	const uint8_t message[] = {'v', 'b', 'o', 'o', 't', '-', 'r', 's',
				   'a', '-', 't', 'e', 's', 't'};
	const vboot::ByteView message_view(message, sizeof(message));

	struct Vector {
		uint32_t algorithm;
		const uint8_t *signature;
		std::size_t signature_size;
	};
	const Vector vectors[] = {
		{0, kRsaSignatureSha1, sizeof(kRsaSignatureSha1)},
		{1, kRsaSignatureSha256, sizeof(kRsaSignatureSha256)},
		{2, kRsaSignatureSha512, sizeof(kRsaSignatureSha512)},
	};
	for (const Vector &vector : vectors) {
		vboot::PublicKey key;
		key.algorithm = vector.algorithm;
		key.bytes.assign(kRsaKeyBlob,
				 kRsaKeyBlob + sizeof(kRsaKeyBlob));
		check(vboot::verify_rsa_pkcs1_v15(
			      key, message_view,
			      vboot::ByteView(vector.signature,
					      vector.signature_size)),
		      "RSA PKCS#1 vector verifies");
		uint8_t altered[sizeof(message)];
		std::memcpy(altered, message, sizeof(message));
		altered[0] ^= 0x01u;
		check(!vboot::verify_rsa_pkcs1_v15(
			      key, vboot::ByteView(altered, sizeof(altered)),
			      vboot::ByteView(vector.signature,
					      vector.signature_size)),
		      "RSA PKCS#1 altered message is rejected");
	}
}

void test_success_and_version_update() {
	const std::vector<uint8_t> body = {0x10, 0x20, 0x30, 0x40, 0x50};
	const std::vector<uint8_t> image =
		build_image(1, 2, vboot::kKeyblockFlagDeveloperNormal |
					  vboot::kKeyblockFlagNonRecovery,
			    body)
			.bytes;
	int calls = 0;
	vboot::VerifyResult result =
		verify_fake(image, vboot::BootMode::Normal, 0x00010001u, &calls);
	check(result.ok(), "valid image is accepted");
	check(calls == 3, "keyblock, preamble and body signatures are checked");
	check(result.key_version == 1, "key version is reported");
	check(result.firmware_version == 2, "firmware version is reported");
	check(result.version == 0x00010002u, "new composite version is returned");
	check(result.version_changed, "version change is reported");
	check(result.body.size == body.size(), "body size is reported");
	check(std::memcmp(result.body.data, body.data(), body.size()) == 0,
	      "body points at the verified payload");
}

void test_rollback_is_rejected() {
	const std::vector<uint8_t> body = {0x10, 0x20, 0x30};
	const std::vector<uint8_t> image =
		build_image(1, 4, vboot::kKeyblockFlagDeveloperNormal |
					  vboot::kKeyblockFlagNonRecovery,
			    body)
			.bytes;
	int calls = 0;
	vboot::VerifyResult result =
		verify_fake(image, vboot::BootMode::Normal, 0x00010005u, &calls);
	check_error(result, vboot::Error::RollbackDetected,
		    "lower firmware version is rejected");
	check(calls == 3, "rollback is checked after all signatures");
	check(result.version == 0x00010005u,
	      "failed verification does not return a new version");
	check(!result.version_changed, "failed verification reports no change");

	const std::vector<uint8_t> older_key_image =
		build_image(1, 0xffff, vboot::kKeyblockFlagDeveloperNormal |
					      vboot::kKeyblockFlagNonRecovery,
			    body)
			.bytes;
	result = verify_fake(older_key_image, vboot::BootMode::Normal,
			     0x00020000u);
	check_error(result, vboot::Error::RollbackDetected,
		    "lower key version cannot be rescued by a higher firmware version");
	check(result.version == 0x00020000u,
	      "rollback failure preserves the persisted version");
}

void test_boot_mode_flags() {
	const std::vector<uint8_t> body = {1, 2, 3};
	const std::vector<uint8_t> normal_image =
		build_image(1, 1, vboot::kKeyblockFlagDeveloperNormal |
					  vboot::kKeyblockFlagNonRecovery,
			    body)
			.bytes;
	vboot::VerifyResult result =
		verify_fake(normal_image, vboot::BootMode::Recovery, 0);
	check_error(result, vboot::Error::BootModeNotAllowed,
		    "recovery mode cannot boot a non-recovery keyblock");
	check(result.version == 0, "mode failure returns no version update");

	const std::vector<uint8_t> recovery_image =
		build_image(1, 1, vboot::kKeyblockFlagRecovery, body).bytes;
	result = verify_fake(recovery_image, vboot::BootMode::Recovery, 0);
	check(result.ok(), "recovery-authorized keyblock boots in recovery");

	const std::vector<uint8_t> developer_image =
		build_image(1, 1, vboot::kKeyblockFlagDeveloperMode |
					  vboot::kKeyblockFlagNonRecovery,
			    body)
			.bytes;
	result = verify_fake(developer_image, vboot::BootMode::Developer, 0);
	check(result.ok(), "developer-authorized keyblock boots in developer mode");
	result = verify_fake(developer_image, vboot::BootMode::Normal, 0);
	check_error(result, vboot::Error::BootModeNotAllowed,
		    "developer-only keyblock is rejected in normal mode");
}

void test_keyblock_bounds() {
	const std::vector<uint8_t> body = {1, 2, 3};
	const std::vector<uint8_t> valid =
		build_image(1, 1, vboot::kKeyblockFlagDeveloperNormal |
					  vboot::kKeyblockFlagNonRecovery,
			    body)
			.bytes;

	std::vector<uint8_t> image = valid;
	image[0] = 'X';
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::KeyblockMagic, "bad magic is rejected");

	image = valid;
	vboot::Keyblock keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.keyblock_size = 0xffffffffu;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::KeyblockSize, "oversized keyblock is rejected");

	image = valid;
	keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.data_key.key_offset = 0;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::DataKeyBounds, "overlapping data key is rejected");

	image = valid;
	keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.data_key.key_size = 0xfffffff0u;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::DataKeyBounds,
		    "overflowing data key size is rejected");

	image = valid;
	keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.keyblock_signature.sig_size = 0xfffffff0u;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::KeyblockSignatureBounds,
		    "truncated keyblock signature is rejected");

	image = valid;
	keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.keyblock_signature.data_size += 16;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::KeyblockSignatureCoverage,
		    "signature coverage extending into signature bytes is rejected");

	image = valid;
	keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.keyblock_hash.sig_size = 64;
	keyblock.keyblock_hash.sig_offset = 0;
	keyblock.keyblock_hash.data_size = 112;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::KeyblockHashBounds,
		    "misplaced keyblock hash is rejected");

	image = valid;
	keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.data_key.key_version = 0x10000u;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::DataKeyVersionRange,
		    "oversized key version is rejected");

	image = valid;
	keyblock = load_struct<vboot::Keyblock>(image, 0);
	keyblock.keyblock_flags |= 0x10u;
	store_struct(image, 0, keyblock);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::KeyblockFlags, "reserved flag bits are rejected");

	image = valid;
	image.resize(32);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::KeyblockTooSmall,
		    "truncated keyblock header is rejected");
}

void test_preamble_bounds() {
	const std::vector<uint8_t> body = {1, 2, 3, 4};
	const std::vector<uint8_t> valid =
		build_image(1, 1, vboot::kKeyblockFlagDeveloperNormal |
					  vboot::kKeyblockFlagNonRecovery,
			    body)
			.bytes;
	const std::size_t preamble_offset = sizeof(vboot::Keyblock) + 16 + 16;

	std::vector<uint8_t> image = valid;
	vboot::FirmwarePreamble preamble =
		load_struct<vboot::FirmwarePreamble>(image, preamble_offset);
	preamble.preamble_size = 0xffffffffu;
	store_struct(image, preamble_offset, preamble);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::PreambleSize,
		    "oversized preamble is rejected");

	image = valid;
	preamble = load_struct<vboot::FirmwarePreamble>(image, preamble_offset);
	preamble.preamble_signature.sig_size = 0xfffffff0u;
	store_struct(image, preamble_offset, preamble);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::PreambleSignatureBounds,
		    "overflowing preamble signature is rejected");

	image = valid;
	preamble = load_struct<vboot::FirmwarePreamble>(image, preamble_offset);
	preamble.preamble_signature.data_size = 0;
	store_struct(image, preamble_offset, preamble);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::PreambleSignatureCoverage,
		    "truncated preamble coverage is rejected");

	image = valid;
	preamble = load_struct<vboot::FirmwarePreamble>(image, preamble_offset);
	preamble.body_signature.data_size = 0xffffffffu;
	store_struct(image, preamble_offset, preamble);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::BodySignatureCoverage,
		    "oversized signed body is rejected");

	image = valid;
	preamble = load_struct<vboot::FirmwarePreamble>(image, preamble_offset);
	preamble.firmware_version = 0x10000u;
	store_struct(image, preamble_offset, preamble);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::FirmwareVersionRange,
		    "oversized firmware version is rejected");

	image = valid;
	image.resize(preamble_offset + 16);
	check_error(verify_fake(image, vboot::BootMode::Normal, 0),
		    vboot::Error::PreambleTooSmall,
		    "truncated firmware preamble is rejected");
}

void test_root_key_failure() {
	const std::vector<uint8_t> image =
		build_image(1, 1, vboot::kKeyblockFlagDeveloperNormal |
					  vboot::kKeyblockFlagNonRecovery,
			    {1, 2, 3})
			.bytes;
	vboot::VerifyResult result =
		vboot::verify_image(image, vboot::BootMode::Normal, 0,
				    [](vboot::PublicKey &) { return false; });
	check_error(result, vboot::Error::RootKeyUnavailable,
		    "root key callback failure is propagated");
	check(result.version == 0, "root key failure returns no version update");
}

} // namespace

int main() {
	test_rsa_vectors();
	test_success_and_version_update();
	test_rollback_is_rejected();
	test_boot_mode_flags();
	test_keyblock_bounds();
	test_preamble_bounds();
	test_root_key_failure();

	if (g_failures != 0) {
		std::cerr << g_failures << " test failure(s)\n";
		return 1;
	}
	std::cout << "all verified boot tests passed\n";
	return 0;
}
