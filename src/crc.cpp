#include "profisafe_v26/crc.hpp"

namespace profisafe::v26 {
namespace {

template <std::uint32_t Width, std::uint32_t Polynomial>
std::uint32_t crc_msb_update(std::uint32_t crc,
                             const std::uint8_t* data,
                             std::size_t size) noexcept {
    std::uint32_t mask = 0xFFFFFFFFU;
    if constexpr (Width < 32U) {
        mask = (std::uint32_t{1} << Width) - 1U;
    }
    constexpr std::uint32_t top_bit = std::uint32_t{1} << (Width - 1U);

    crc &= mask;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= static_cast<std::uint32_t>(data[i]) << (Width - 8U);
        crc &= mask;
        for (unsigned bit = 0; bit < 8U; ++bit) {
            if ((crc & top_bit) != 0U) {
                crc = ((crc << 1) ^ Polynomial) & mask;
            } else {
                crc = (crc << 1) & mask;
            }
        }
    }
    return crc;
}

} // namespace

std::uint16_t crc16_f_par_update(std::uint16_t crc,
                                  const std::uint8_t* data,
                                  std::size_t size) noexcept {
    return static_cast<std::uint16_t>(
        crc_msb_update<16U, kFParCrcPolynomial>(crc, data, size));
}

std::uint32_t crc24_update(std::uint32_t crc,
                          const std::uint8_t* data,
                          std::size_t size) noexcept {
    return crc_msb_update<24U, kCrc24Polynomial>(crc, data, size);
}

std::uint32_t crc32_update(std::uint32_t crc,
                           const std::uint8_t* data,
                           std::size_t size) noexcept {
    return crc_msb_update<32U, kCrc32Polynomial>(crc, data, size);
}

std::uint16_t crc16_f_par(const std::uint8_t* data,
                          std::size_t size,
                          std::uint16_t seed) noexcept {
    return crc16_f_par_update(seed, data, size);
}

std::uint16_t crc16_f_par(const std::vector<std::uint8_t>& data,
                          std::uint16_t seed) noexcept {
    return crc16_f_par(data.data(), data.size(), seed);
}

std::uint32_t crc24(const std::uint8_t* data,
                   std::size_t size,
                   std::uint32_t seed) noexcept {
    return crc24_update(seed, data, size);
}

std::uint32_t crc24(const std::vector<std::uint8_t>& data,
                    std::uint32_t seed) noexcept {
    return crc24(data.data(), data.size(), seed);
}

std::uint32_t crc32_f4acfb13(const std::uint8_t* data,
                             std::size_t size,
                             std::uint32_t seed) noexcept {
    return crc32_update(seed, data, size);
}

std::uint32_t crc32_f4acfb13(const std::vector<std::uint8_t>& data,
                             std::uint32_t seed) noexcept {
    return crc32_f4acfb13(data.data(), data.size(), seed);
}

std::array<std::uint8_t, 3> encode_crc24_big_endian(std::uint32_t value) noexcept {
    return {
        static_cast<std::uint8_t>((value >> 16) & 0xFFU),
        static_cast<std::uint8_t>((value >> 8) & 0xFFU),
        static_cast<std::uint8_t>(value & 0xFFU),
    };
}

std::array<std::uint8_t, 4> encode_crc32_big_endian(std::uint32_t value) noexcept {
    return {
        static_cast<std::uint8_t>((value >> 24) & 0xFFU),
        static_cast<std::uint8_t>((value >> 16) & 0xFFU),
        static_cast<std::uint8_t>((value >> 8) & 0xFFU),
        static_cast<std::uint8_t>(value & 0xFFU),
    };
}

std::uint32_t decode_crc24_big_endian(const std::uint8_t* bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 16) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           static_cast<std::uint32_t>(bytes[2]);
}

std::uint32_t decode_crc32_big_endian(const std::uint8_t* bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) |
           (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) |
           static_cast<std::uint32_t>(bytes[3]);
}

std::uint32_t calculate_crc2(const std::uint8_t* pdu_with_control_status,
                             std::size_t pdu_size,
                             std::uint16_t f_par_crc,
                             std::uint32_t mnr,
                             CrcLength crc_length) noexcept {
    const std::uint32_t mnr_mask = 0x00FFFFFFU;
    const std::uint8_t mnr_bytes[3] = {
        static_cast<std::uint8_t>((mnr >> 16) & 0xFFU),
        static_cast<std::uint8_t>((mnr >> 8) & 0xFFU),
        static_cast<std::uint8_t>(mnr & 0xFFU),
    };

    if (crc_length == CrcLength::Crc32) {
        std::uint32_t crc = crc32_update(static_cast<std::uint32_t>(f_par_crc),
                                         pdu_with_control_status, pdu_size);
        crc = crc32_update(crc, mnr_bytes, sizeof(mnr_bytes));
        return crc;
    }

    std::uint32_t crc = crc24_update(static_cast<std::uint32_t>(f_par_crc) & mnr_mask,
                                     pdu_with_control_status, pdu_size);
    crc = crc24_update(crc, mnr_bytes, sizeof(mnr_bytes));
    return crc & mnr_mask;
}

std::uint32_t calculate_crc2(const std::vector<std::uint8_t>& pdu_with_control_status,
                            std::uint16_t f_par_crc,
                            std::uint32_t mnr,
                            CrcLength crc_length) noexcept {
    return calculate_crc2(pdu_with_control_status.data(),
                          pdu_with_control_status.size(),
                          f_par_crc, mnr, crc_length);
}

} // namespace profisafe::v26
