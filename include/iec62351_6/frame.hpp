#pragma once

#include "iec62351_6/types.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace iec62351_6 {

ParseResult parseFrame(const uint8_t* data, size_t size);
ParseResult parseFrame(const std::vector<uint8_t>& frame);

std::vector<uint8_t> encodeExtendedSecurity(const ExtendedSecurityInfo& security);
std::vector<uint8_t> encodeGoosePayload(const GooseFields& goose);
std::vector<uint8_t> encodeSvPayload(const SvFields& sv);

std::vector<uint8_t> computeMac(Algorithm algorithm, const KeyMaterial& key,
                                const uint8_t* signed_bytes, size_t signed_size,
                                const std::array<uint8_t, kAesIvSize>& initialization_vector);
std::vector<uint8_t> computeMac(const Frame& frame, const KeyMaterial& key);

std::vector<uint8_t> buildFrame(uint16_t app_id, uint16_t key_version,
                                const ExtendedSecurityInfo& security,
                                const std::vector<uint8_t>& application_payload,
                                const KeyMaterial& key);
std::vector<uint8_t> buildFrame(uint16_t app_id, uint16_t key_version,
                                const ExtendedSecurityInfo& security,
                                const std::vector<uint8_t>& application_payload,
                                const std::vector<uint8_t>& key_secret);

std::vector<uint8_t> buildGooseFrame(uint16_t app_id, uint16_t key_version,
                                      const GooseFields& goose,
                                      const ExtendedSecurityInfo& security,
                                      const KeyMaterial& key);
std::vector<uint8_t> buildGooseFrame(uint16_t app_id, uint16_t key_version,
                                     const GooseFields& goose,
                                     const ExtendedSecurityInfo& security,
                                     const std::vector<uint8_t>& key_secret);

std::vector<uint8_t> buildSvFrame(uint16_t app_id, uint16_t key_version,
                                  const SvFields& sv,
                                  const ExtendedSecurityInfo& security,
                                  const KeyMaterial& key);
std::vector<uint8_t> buildSvFrame(uint16_t app_id, uint16_t key_version,
                                   const SvFields& sv,
                                   const ExtendedSecurityInfo& security,
                                   const std::vector<uint8_t>& key_secret);

}  // namespace iec62351_6
