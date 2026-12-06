#pragma once

#include "felica/protocol.hpp"

namespace felica::internal {

enum class Direction {
    CardToReader,
    ReaderToCard
};

enum class AuthIvPurpose : Byte {
    M2r = 0x01,
    M3r = 0x02,
    M3c = 0x03
};

Block computeM2r(const Key& sk1,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c);

Block computeM3r(const Key& sk1,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c,
                 const Block& m2r);

Block computeM3c(const Key& sk1,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c,
                 const Block& m2r);

Block computeM4r(const Key& sk2,
                 const Idm& idm,
                 const std::vector<std::uint16_t>& services,
                 const Challenge& m1c,
                 const Challenge& m2c,
                 const Block& m2r,
                 const Block& m3c);

Block authIv(const Key& sk1,
             const Idm& idm,
             const std::vector<std::uint16_t>& services,
             const Challenge& m1c,
             const Challenge& m2c,
             Direction direction,
             AuthIvPurpose purpose);

Mac readRequestMac(const Key& sk2,
                   const Idm& idm,
                   std::uint16_t service_code,
                   const std::vector<std::uint16_t>& blocks,
                   std::uint32_t wcnt);

Mac readResponseMac(const Key& sk2,
                    CardStatus status,
                    const Idm& idm,
                    std::uint16_t service_code,
                    const std::vector<std::uint16_t>& blocks,
                    std::uint32_t wcnt,
                    const std::vector<Block>& data);

Mac writeRequestMac(const Key& sk2,
                    const Idm& idm,
                    std::uint16_t service_code,
                    std::uint16_t block_number,
                    std::uint32_t wcnt,
                    const Block& data);

Mac writeResponseMac(const Key& sk2,
                     CardStatus status,
                     const Idm& idm,
                     std::uint16_t service_code,
                     std::uint16_t block_number,
                     std::uint32_t wcnt);

ErrorCode errorFromCardStatus(Byte status) noexcept;

}  // namespace felica::internal
