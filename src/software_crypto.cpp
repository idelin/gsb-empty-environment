#include "nvme_dhchap/nvme_dhchap.hpp"

#include "bigint.hpp"
#include "crypto_sha.hpp"
#include "ffdhe_params.hpp"

#include <chrono>
#include <random>
#include <stdexcept>

namespace nvme_dhchap {

namespace {

const SoftwareDhGroupParams* find_group_params(DhGroupId group) {
  const auto id = static_cast<std::uint8_t>(group);
  for (std::size_t i = 0; i < kSoftwareDhGroupCount; ++i) {
    if (kSoftwareDhGroups[i].group_id == id) return &kSoftwareDhGroups[i];
  }
  return nullptr;
}

Bytes random_bytes_impl(std::size_t length) {
  Bytes out(length);
  std::random_device rd;
  std::mt19937_64 rng(
      std::chrono::steady_clock::now().time_since_epoch().count() ^
      static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&length)) ^
      (static_cast<std::uint64_t>(rd()) << 32) ^ rd());
  for (std::size_t i = 0; i < length; ++i) {
    out[i] = static_cast<std::uint8_t>(rng() & 0xffu);
  }
  return out;
}

} // namespace

Bytes CallbackCryptoProvider::hash(HashId alg, const std::uint8_t* data,
                                   std::size_t length) {
  if (!callbacks_.hash) return {};
  return callbacks_.hash(alg, Bytes(data, data + length));
}

Bytes CallbackCryptoProvider::hmac(HashId alg, const std::uint8_t* key,
                                   std::size_t key_length,
                                   const std::uint8_t* message,
                                   std::size_t message_length) {
  if (!callbacks_.hmac) return {};
  return callbacks_.hmac(alg, Bytes(key, key + key_length),
                         Bytes(message, message + message_length));
}

Bytes CallbackCryptoProvider::dh_generate(DhGroupId group, Bytes& public_out) {
  if (!callbacks_.dh_generate) return {};
  return callbacks_.dh_generate(group, public_out);
}

Bytes CallbackCryptoProvider::dh_shared(DhGroupId group, const Bytes& priv,
                                       const Bytes& peer_public) {
  if (!callbacks_.dh_shared) return {};
  return callbacks_.dh_shared(group, priv, peer_public);
}

Bytes CallbackCryptoProvider::random_bytes(std::size_t length) {
  if (!callbacks_.random) return {};
  return callbacks_.random(length);
}

Bytes SoftwareCryptoProvider::hash(HashId alg, const std::uint8_t* data,
                                   std::size_t length) {
  switch (alg) {
    case HashId::Sha256: return sha256_digest(data, length);
    case HashId::Sha384: return sha384_digest(data, length);
    case HashId::Sha512: return sha512_digest(data, length);
  }
  return {};
}

Bytes SoftwareCryptoProvider::hmac(HashId alg, const std::uint8_t* key,
                                  std::size_t key_length,
                                  const std::uint8_t* message,
                                  std::size_t message_length) {
  return hmac_sha(static_cast<std::uint8_t>(alg), key, key_length, message,
                  message_length);
}

Bytes SoftwareCryptoProvider::random_bytes(std::size_t length) {
  return random_bytes_impl(length);
}

Bytes SoftwareCryptoProvider::dh_generate(DhGroupId group, Bytes& public_out) {
  const SoftwareDhGroupParams* params = find_group_params(group);
  if (params == nullptr) return {};

  BigInt prime = BigInt::from_hex(params->prime_hex);
  BigInt generator = BigInt::from_hex(params->generator_hex);

  Bytes random_scalar = random_bytes_impl(params->prime_bytes);
  BigInt private_value = BigInt::from_bytes_be(random_scalar.data(),
                                              random_scalar.size());
  private_value = private_value.modulo(prime);
  if (private_value < BigInt(2)) private_value = BigInt(2);

  BigInt public_value = BigInt::pow_mod(generator, private_value, prime);
  public_out = public_value.to_bytes_be(params->prime_bytes);
  return private_value.to_bytes_be(params->prime_bytes);
}

Bytes SoftwareCryptoProvider::dh_shared(DhGroupId group, const Bytes& priv,
                                        const Bytes& peer_public) {
  const SoftwareDhGroupParams* params = find_group_params(group);
  if (params == nullptr || priv.empty() || peer_public.empty()) return {};

  BigInt prime = BigInt::from_hex(params->prime_hex);
  BigInt private_value = BigInt::from_bytes_be(priv.data(), priv.size());
  BigInt peer_value = BigInt::from_bytes_be(peer_public.data(),
                                            peer_public.size());
  if (peer_value >= prime || peer_value == BigInt(0)) return {};

  BigInt shared = BigInt::pow_mod(peer_value, private_value, prime);
  return shared.to_bytes_be(params->prime_bytes);
}

} // namespace nvme_dhchap
