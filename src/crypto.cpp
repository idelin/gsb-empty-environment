#include "crypto_internal.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace vboot {

namespace {

uint32_t rotate_left(uint32_t value, unsigned count) {
	return (value << count) | (value >> (32u - count));
}

uint32_t rotate_right(uint32_t value, unsigned count) {
	return (value >> count) | (value << (32u - count));
}

uint64_t rotate_right64(uint64_t value, unsigned count) {
	return (value >> count) | (value << (64u - count));
}

uint32_t read_be32(const uint8_t *data) {
	return (static_cast<uint32_t>(data[0]) << 24u) |
	       (static_cast<uint32_t>(data[1]) << 16u) |
	       (static_cast<uint32_t>(data[2]) << 8u) |
	       static_cast<uint32_t>(data[3]);
}

uint64_t read_be64(const uint8_t *data) {
	return (static_cast<uint64_t>(read_be32(data)) << 32u) |
	       read_be32(data + 4);
}

void write_be32(uint8_t *data, uint32_t value) {
	data[0] = static_cast<uint8_t>(value >> 24u);
	data[1] = static_cast<uint8_t>(value >> 16u);
	data[2] = static_cast<uint8_t>(value >> 8u);
	data[3] = static_cast<uint8_t>(value);
}

void write_be64(uint8_t *data, uint64_t value) {
	write_be32(data, static_cast<uint32_t>(value >> 32u));
	write_be32(data + 4, static_cast<uint32_t>(value));
}

void sha1_block(std::array<uint32_t, 5> &state, const uint8_t *block) {
	uint32_t words[80];
	for (unsigned i = 0; i < 16; ++i)
		words[i] = read_be32(block + i * 4u);
	for (unsigned i = 16; i < 80; ++i)
		words[i] = rotate_left(words[i - 3] ^ words[i - 8] ^
					       words[i - 14] ^ words[i - 16],
				       1);

	uint32_t a = state[0];
	uint32_t b = state[1];
	uint32_t c = state[2];
	uint32_t d = state[3];
	uint32_t e = state[4];
	for (unsigned i = 0; i < 80; ++i) {
		uint32_t function = 0;
		uint32_t constant = 0;
		if (i < 20) {
			function = (b & c) | ((~b) & d);
			constant = 0x5a827999u;
		} else if (i < 40) {
			function = b ^ c ^ d;
			constant = 0x6ed9eba1u;
		} else if (i < 60) {
			function = (b & c) | (b & d) | (c & d);
			constant = 0x8f1bbcdcu;
		} else {
			function = b ^ c ^ d;
			constant = 0xca62c1d6u;
		}
		const uint32_t temporary =
			rotate_left(a, 5) + function + e + constant + words[i];
		e = d;
		d = c;
		c = rotate_left(b, 30);
		b = a;
		a = temporary;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
}

std::vector<uint8_t> sha1(ByteView data) {
	std::vector<uint8_t> message;
	if (!data.empty())
		message.assign(data.data, data.data + data.size);
	const std::size_t original_size = message.size();
	message.push_back(0x80);
	while (message.size() % 64u != 56u)
		message.push_back(0);
	message.resize(message.size() + 8u, 0);
	write_be64(message.data() + message.size() - 8u,
		   static_cast<uint64_t>(original_size) * 8u);

	std::array<uint32_t, 5> state = {
		0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
	for (std::size_t offset = 0; offset < message.size(); offset += 64)
		sha1_block(state, message.data() + offset);

	std::vector<uint8_t> digest(20);
	for (unsigned i = 0; i < 5; ++i)
		write_be32(digest.data() + i * 4u, state[i]);
	return digest;
}

void sha256_block(std::array<uint32_t, 8> &state, const uint8_t *block) {
	static constexpr uint32_t constants[64] = {
		0x428a2f98u, 0x71374491u, 0xb5c0fbcFu, 0xe9b5dba5u,
		0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
		0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
		0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
		0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
		0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
		0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
		0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
		0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
		0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
		0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
		0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
		0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
		0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
		0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
		0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

	uint32_t words[64];
	for (unsigned i = 0; i < 16; ++i)
		words[i] = read_be32(block + i * 4u);
	for (unsigned i = 16; i < 64; ++i) {
		const uint32_t s0 = rotate_right(words[i - 15], 7) ^
				    rotate_right(words[i - 15], 18) ^
				    (words[i - 15] >> 3u);
		const uint32_t s1 = rotate_right(words[i - 2], 17) ^
				    rotate_right(words[i - 2], 19) ^
				    (words[i - 2] >> 10u);
		words[i] = words[i - 16] + s0 + words[i - 7] + s1;
	}

	uint32_t a = state[0];
	uint32_t b = state[1];
	uint32_t c = state[2];
	uint32_t d = state[3];
	uint32_t e = state[4];
	uint32_t f = state[5];
	uint32_t g = state[6];
	uint32_t h = state[7];
	for (unsigned i = 0; i < 64; ++i) {
		const uint32_t s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^
				    rotate_right(e, 25);
		const uint32_t choice = (e & f) ^ ((~e) & g);
		const uint32_t temporary1 =
			h + s1 + choice + constants[i] + words[i];
		const uint32_t s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^
				    rotate_right(a, 22);
		const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
		const uint32_t temporary2 = s0 + majority;
		h = g;
		g = f;
		f = e;
		e = d + temporary1;
		d = c;
		c = b;
		b = a;
		a = temporary1 + temporary2;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
}

std::vector<uint8_t> sha256(ByteView data) {
	std::vector<uint8_t> message;
	if (!data.empty())
		message.assign(data.data, data.data + data.size);
	const std::size_t original_size = message.size();
	message.push_back(0x80);
	while (message.size() % 64u != 56u)
		message.push_back(0);
	message.resize(message.size() + 8u, 0);
	write_be64(message.data() + message.size() - 8u,
		   static_cast<uint64_t>(original_size) * 8u);

	std::array<uint32_t, 8> state = {
		0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
		0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
	for (std::size_t offset = 0; offset < message.size(); offset += 64)
		sha256_block(state, message.data() + offset);

	std::vector<uint8_t> digest(32);
	for (unsigned i = 0; i < 8; ++i)
		write_be32(digest.data() + i * 4u, state[i]);
	return digest;
}

void sha512_block(std::array<uint64_t, 8> &state, const uint8_t *block) {
	static constexpr uint64_t constants[80] = {
		0x428a2f98d728ae22ull, 0x7137449123ef65cdull,
		0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
		0x3956c25bf348b538ull, 0x59f111f1b605d019ull,
		0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
		0xd807aa98a3030242ull, 0x12835b0145706fbeull,
		0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
		0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull,
		0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
		0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull,
		0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
		0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull,
		0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
		0x983e5152ee66dfabull, 0xa831c66d2db43210ull,
		0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
		0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
		0x06ca6351e003826full, 0x142929670a0e6e70ull,
		0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull,
		0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
		0x650a73548baf63deull, 0x766a0abb3c77b2a8ull,
		0x81c2c92e47edaee6ull, 0x92722c851482353bull,
		0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull,
		0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
		0xd192e819d6ef5218ull, 0xd69906245565a910ull,
		0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
		0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull,
		0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
		0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull,
		0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
		0x748f82ee5defb2fcull, 0x78a5636f43172f60ull,
		0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
		0x90befffa23631e28ull, 0xa4506cebde82bde9ull,
		0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
		0xca273eceea26619cull, 0xd186b8c721c0c207ull,
		0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
		0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull,
		0x113f9804bef90daeull, 0x1b710b35131c471bull,
		0x28db77f523047d84ull, 0x32caab7b40c72493ull,
		0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
		0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull,
		0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull};

	uint64_t words[80];
	for (unsigned i = 0; i < 16; ++i)
		words[i] = read_be64(block + i * 8u);
	for (unsigned i = 16; i < 80; ++i) {
		const uint64_t s0 = rotate_right64(words[i - 15], 1) ^
				    rotate_right64(words[i - 15], 8) ^
				    (words[i - 15] >> 7u);
		const uint64_t s1 = rotate_right64(words[i - 2], 19) ^
				    rotate_right64(words[i - 2], 61) ^
				    (words[i - 2] >> 6u);
		words[i] = words[i - 16] + s0 + words[i - 7] + s1;
	}

	uint64_t a = state[0];
	uint64_t b = state[1];
	uint64_t c = state[2];
	uint64_t d = state[3];
	uint64_t e = state[4];
	uint64_t f = state[5];
	uint64_t g = state[6];
	uint64_t h = state[7];
	for (unsigned i = 0; i < 80; ++i) {
		const uint64_t s1 = rotate_right64(e, 14) ^
				    rotate_right64(e, 18) ^
				    rotate_right64(e, 41);
		const uint64_t choice = (e & f) ^ ((~e) & g);
		const uint64_t temporary1 =
			h + s1 + choice + constants[i] + words[i];
		const uint64_t s0 = rotate_right64(a, 28) ^
				    rotate_right64(a, 34) ^
				    rotate_right64(a, 39);
		const uint64_t majority = (a & b) ^ (a & c) ^ (b & c);
		const uint64_t temporary2 = s0 + majority;
		h = g;
		g = f;
		f = e;
		e = d + temporary1;
		d = c;
		c = b;
		b = a;
		a = temporary1 + temporary2;
	}
	state[0] += a;
	state[1] += b;
	state[2] += c;
	state[3] += d;
	state[4] += e;
	state[5] += f;
	state[6] += g;
	state[7] += h;
}

std::vector<uint8_t> sha512(ByteView data) {
	std::vector<uint8_t> message;
	if (!data.empty())
		message.assign(data.data, data.data + data.size);
	const std::size_t original_size = message.size();
	message.push_back(0x80);
	while (message.size() % 128u != 112u)
		message.push_back(0);
	message.resize(message.size() + 16u, 0);
	write_be64(message.data() + message.size() - 16u,
		   static_cast<uint64_t>(original_size) >> 61u);
	write_be64(message.data() + message.size() - 8u,
		   static_cast<uint64_t>(original_size) << 3u);

	std::array<uint64_t, 8> state = {
		0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull,
		0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
		0x510e527fade682d1ull, 0x9b05688c2b3e6c1full,
		0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull};
	for (std::size_t offset = 0; offset < message.size(); offset += 128)
		sha512_block(state, message.data() + offset);

	std::vector<uint8_t> digest(64);
	for (unsigned i = 0; i < 8; ++i)
		write_be64(digest.data() + i * 8u, state[i]);
	return digest;
}

uint32_t read_le32(const uint8_t *data) {
	return static_cast<uint32_t>(data[0]) |
	       (static_cast<uint32_t>(data[1]) << 8u) |
	       (static_cast<uint32_t>(data[2]) << 16u) |
	       (static_cast<uint32_t>(data[3]) << 24u);
}

uint32_t montgomery_factor(uint32_t modulus_low) {
	uint32_t inverse = 1;
	for (unsigned i = 0; i < 5; ++i)
		inverse *= 2u - modulus_low * inverse;
	return 0u - inverse;
}

int compare_vectors(const std::vector<uint32_t> &lhs,
		    const std::vector<uint32_t> &rhs, std::size_t count) {
	for (std::size_t i = count; i > 0; --i) {
		const uint32_t l = i <= lhs.size() ? lhs[i - 1] : 0;
		const uint32_t r = i <= rhs.size() ? rhs[i - 1] : 0;
		if (l < r)
			return -1;
		if (l > r)
			return 1;
	}
	return 0;
}

void subtract_modulus(std::vector<uint32_t> &value,
		      const std::vector<uint32_t> &modulus) {
	uint64_t borrow = 0;
	for (std::size_t i = 0; i < value.size(); ++i) {
		const uint64_t subtrahend =
			(i < modulus.size() ? modulus[i] : 0u) + borrow;
		const uint64_t current = value[i];
		if (current < subtrahend) {
			value[i] =
				static_cast<uint32_t>(current + (1ull << 32u) -
						      subtrahend);
			borrow = 1;
		} else {
			value[i] = static_cast<uint32_t>(current - subtrahend);
			borrow = 0;
		}
	}
}

std::vector<uint32_t> double_mod(const std::vector<uint32_t> &value,
				 const std::vector<uint32_t> &modulus) {
	std::vector<uint32_t> result(value.size() + 1, 0);
	uint64_t carry = 0;
	for (std::size_t i = 0; i < value.size(); ++i) {
		const uint64_t shifted =
			(static_cast<uint64_t>(value[i]) << 1u) | carry;
		result[i] = static_cast<uint32_t>(shifted);
		carry = shifted >> 32u;
	}
	result[value.size()] = static_cast<uint32_t>(carry);
	if (compare_vectors(result, modulus, result.size()) >= 0)
		subtract_modulus(result, modulus);
	while (result.size() > modulus.size() && result.back() == 0)
		result.pop_back();
	return result;
}

std::vector<uint32_t>
montgomery_multiply(const std::vector<uint32_t> &lhs,
		    const std::vector<uint32_t> &rhs,
		    const std::vector<uint32_t> &modulus,
		    uint32_t factor) {
	const std::size_t count = modulus.size();
	std::vector<uint32_t> product(2 * count + 2, 0);

	for (std::size_t i = 0; i < count; ++i) {
		uint64_t carry = 0;
		for (std::size_t j = 0; j < count; ++j) {
			const uint64_t sum =
				static_cast<uint64_t>(product[i + j]) +
				static_cast<uint64_t>(lhs[i]) * rhs[j] + carry;
			product[i + j] = static_cast<uint32_t>(sum);
			carry = sum >> 32u;
		}
		std::size_t index = i + count;
		while (carry != 0) {
			const uint64_t sum =
				static_cast<uint64_t>(product[index]) + carry;
			product[index] = static_cast<uint32_t>(sum);
			carry = sum >> 32u;
			++index;
		}
	}

	for (std::size_t i = 0; i < count; ++i) {
		const uint32_t multiplier =
			product[i] * factor;
		uint64_t carry = 0;
		for (std::size_t j = 0; j < count; ++j) {
			const uint64_t sum =
				static_cast<uint64_t>(product[i + j]) +
				static_cast<uint64_t>(multiplier) * modulus[j] +
				carry;
			product[i + j] = static_cast<uint32_t>(sum);
			carry = sum >> 32u;
		}
		std::size_t index = i + count;
		while (carry != 0) {
			const uint64_t sum =
				static_cast<uint64_t>(product[index]) + carry;
			product[index] = static_cast<uint32_t>(sum);
			carry = sum >> 32u;
			++index;
		}
	}

	std::vector<uint32_t> result(count + 2, 0);
	for (std::size_t i = 0; i < result.size(); ++i)
		result[i] = product[count + i];
	if (compare_vectors(result, modulus, result.size()) >= 0)
		subtract_modulus(result, modulus);
	while (result.size() > count)
		result.pop_back();
	return result;
}

std::vector<uint32_t> big_endian_to_limbs(ByteView bytes) {
	const std::size_t count = (bytes.size + 3u) / 4u;
	std::vector<uint32_t> limbs(count, 0);
	for (std::size_t i = 0; i < count; ++i) {
		uint32_t limb = 0;
		for (unsigned j = 0; j < 4; ++j) {
			const std::size_t byte_index = (i * 4u) + j;
			if (byte_index < bytes.size) {
				const std::size_t from_end = bytes.size - 1u - byte_index;
				limb |= static_cast<uint32_t>(bytes.data[from_end])
					<< (j * 8u);
			}
		}
		limbs[i] = limb;
	}
	return limbs;
}

std::vector<uint8_t> limbs_to_big_endian(const std::vector<uint32_t> &limbs,
					 std::size_t byte_count) {
	std::vector<uint8_t> bytes(byte_count, 0);
	for (std::size_t i = 0; i < byte_count; ++i) {
		const std::size_t limb_index = i / 4u;
		const unsigned shift = (i % 4u) * 8u;
		const uint32_t limb =
			limb_index < limbs.size() ? limbs[limb_index] : 0;
		bytes[byte_count - 1u - i] =
			static_cast<uint8_t>(limb >> shift);
	}
	return bytes;
}

struct RsaKey {
	std::vector<uint32_t> modulus;
	uint32_t exponent = 0;
	std::size_t byte_count = 0;
};

bool parse_rsa_key(const PublicKey &key, RsaKey &parsed, std::string *reason) {
	if (key.bytes.size() < 24) {
		if (reason)
			*reason = "packed RSA key is too small";
		return false;
	}
	const uint32_t limb_count = read_le32(key.bytes.data());
	if (limb_count == 0 || limb_count > 256 ||
	    limb_count != static_cast<uint32_t>(
			    (key.bytes.size() - 16u) / 8u)) {
		if (reason)
			*reason = "packed RSA key modulus size is invalid";
		return false;
	}
	const std::size_t expected_size =
		8u + static_cast<std::size_t>(limb_count) * 8u + 8u;
	if (key.bytes.size() < expected_size) {
		if (reason)
			*reason = "packed RSA key is truncated";
		return false;
	}

	parsed.modulus.resize(limb_count);
	for (std::size_t i = 0; i < limb_count; ++i)
		parsed.modulus[i] = read_le32(key.bytes.data() + 8u + i * 4u);
	parsed.exponent =
		read_le32(key.bytes.data() + 8u + limb_count * 8u);
	parsed.byte_count = limb_count * 4u;
	if ((parsed.modulus[limb_count - 1] & 0x80000000u) == 0 ||
	    (parsed.modulus[0] & 1u) == 0 || parsed.exponent < 3u) {
		if (reason)
			*reason = "packed RSA key values are invalid";
		return false;
	}
	return true;
}

std::vector<uint8_t> hash_for_algorithm(uint32_t algorithm, ByteView data,
					bool *ok) {
	switch (algorithm) {
	case 0:
	case 3:
	case 6:
		*ok = true;
		return sha1(data);
	case 1:
	case 4:
	case 7:
		*ok = true;
		return sha256(data);
	case 2:
	case 5:
	case 8:
	case 9:
		*ok = true;
		return sha512(data);
	default:
		*ok = false;
		return {};
	}
}

std::vector<uint8_t> digest_info_prefix(uint32_t algorithm) {
	switch (algorithm) {
	case 0:
	case 3:
	case 6:
		return {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e,
			0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
	case 1:
	case 4:
	case 7:
		return {0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86,
			0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05,
			0x00, 0x04, 0x20};
	case 2:
	case 5:
	case 8:
	case 9:
		return {0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86,
			0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03, 0x05,
			0x00, 0x04, 0x40};
	default:
		return {};
	}
}

} // namespace

namespace internal {

bool compute_sha512(ByteView data, std::vector<uint8_t> &digest) {
	digest = sha512(data);
	return digest.size() == kRsaSha512DigestSize;
}

bool constant_time_equal(ByteView lhs, ByteView rhs) {
	if (lhs.size != rhs.size)
		return false;
	uint8_t difference = 0;
	for (std::size_t i = 0; i < lhs.size; ++i)
		difference |= lhs.data[i] ^ rhs.data[i];
	return difference == 0;
}

} // namespace internal

bool verify_rsa_pkcs1_v15(const PublicKey &key, ByteView signed_data,
			  ByteView signature, std::string *reason) {
	RsaKey rsa;
	if (!parse_rsa_key(key, rsa, reason))
		return false;
	if (signature.size != rsa.byte_count || signature.data == nullptr) {
		if (reason)
			*reason = "signature length does not match modulus";
		return false;
	}

	uint32_t expected_limbs = 0;
	switch (key.algorithm) {
	case 0:
	case 1:
	case 2:
		expected_limbs = 32;
		break;
	case 3:
	case 4:
	case 5:
		expected_limbs = 64;
		break;
	case 6:
	case 7:
	case 8:
		expected_limbs = 128;
		break;
	case 9:
		expected_limbs = 256;
		break;
	default:
		if (reason)
			*reason = "unsupported RSA algorithm";
		return false;
	}
	if (rsa.modulus.size() != expected_limbs) {
		if (reason)
			*reason = "key size does not match algorithm";
		return false;
	}

	const std::vector<uint32_t> encrypted =
		big_endian_to_limbs(ByteView(signature.data, signature.size));
	if (compare_vectors(encrypted, rsa.modulus, rsa.modulus.size()) >= 0) {
		if (reason)
			*reason = "signature is not below the modulus";
		return false;
	}

	bool hash_ok = false;
	const std::vector<uint8_t> digest =
		hash_for_algorithm(key.algorithm, signed_data, &hash_ok);
	if (!hash_ok) {
		if (reason)
			*reason = "unsupported digest algorithm";
		return false;
	}
	const std::vector<uint8_t> prefix = digest_info_prefix(key.algorithm);
	if (prefix.empty()) {
		if (reason)
			*reason = "unsupported digest encoding";
		return false;
	}

	const std::size_t padding_size =
		rsa.byte_count - prefix.size() - digest.size() - 3u;
	if (prefix.size() + digest.size() + 3u > rsa.byte_count) {
		if (reason)
			*reason = "digest does not fit RSA modulus";
		return false;
	}
	std::vector<uint8_t> expected(rsa.byte_count, 0xff);
	expected[0] = 0x00;
	expected[1] = 0x01;
	std::fill(expected.begin() + 2,
		  expected.begin() + 2 + padding_size, 0xff);
	expected[2 + padding_size] = 0x00;
	std::copy(prefix.begin(), prefix.end(),
		  expected.begin() + 3 + padding_size);
	std::copy(digest.begin(), digest.end(),
		  expected.begin() + 3 + padding_size + prefix.size());

	const uint32_t factor = montgomery_factor(rsa.modulus[0]);
	std::vector<uint32_t> base = encrypted;
	while (base.size() < rsa.modulus.size())
		base.push_back(0);
	for (std::size_t i = 0; i < rsa.modulus.size() * 32u; ++i)
		base = double_mod(base, rsa.modulus);

	std::vector<uint32_t> one(rsa.modulus.size(), 0);
	one[0] = 1;
	std::vector<uint32_t> accumulator;
	bool started = false;
	for (int bit = 31; bit >= 0; --bit) {
		const uint32_t mask = 1u << static_cast<unsigned>(bit);
		if (!started) {
			if ((rsa.exponent & mask) != 0u) {
				accumulator = base;
				started = true;
			}
			continue;
		}
		accumulator = montgomery_multiply(accumulator, accumulator,
						  rsa.modulus, factor);
		if ((rsa.exponent & mask) != 0u)
			accumulator =
				montgomery_multiply(accumulator, base, rsa.modulus,
						    factor);
	}
	if (!started) {
		if (reason)
			*reason = "RSA exponent is zero";
		return false;
	}
	accumulator =
		montgomery_multiply(accumulator, one, rsa.modulus, factor);
	const std::vector<uint8_t> recovered =
		limbs_to_big_endian(accumulator, rsa.byte_count);
	if (!internal::constant_time_equal(ByteView(expected), ByteView(recovered))) {
		if (reason)
			*reason = "PKCS#1 v1.5 padding or digest mismatch";
		return false;
	}
	if (reason)
		*reason = "ok";
	return true;
}

} // namespace vboot
