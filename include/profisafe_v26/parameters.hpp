#pragma once

#include "profisafe_v26/crc.hpp"
#include "profisafe_v26/error.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace profisafe::v26 {

enum class SilLevel : std::uint8_t {
    Sil1 = 0,
    Sil2 = 1,
    Sil3 = 2,
    NoSil = 3,
};

// Canonical, embeddable F-Parameter record used by this library.
//
// The ordered record follows the public PROFIsafe F-Parameter layout:
// F_Prm_Flag1, F_Prm_Flag2, F_Source_Add, F_Dest_Add, F_WD_Time,
// optional F_iPar_CRC, then F_Par_CRC (CRC-16/0x4EAB, big-endian).
// Multi-byte integers are big-endian on the wire.
struct FParameterBlock {
    bool f_check_i_par = false;
    SilLevel f_sil = SilLevel::Sil3;
    CrcLength f_crc_length = CrcLength::Crc24;

    // PROFIsafe V2.6 F_CRC_Seed selection.  The required verification path
    // binds F_Par_CRC as the CRC2 seed and the hidden 24-bit MNR into CRC2.
    bool f_crc_seed = true;

    std::uint8_t f_block_id = 1;
    std::uint8_t f_par_version = 1;
    std::uint16_t f_source_add = 1;
    std::uint16_t f_dest_add = 2;
    std::uint16_t f_wd_time_ms = 150;
    std::uint32_t f_i_par_crc = 0;
    std::uint16_t f_par_crc = 0;
};

constexpr std::size_t kFParameterBasicSize = 10;
constexpr std::size_t kFParameterWithIParSize = 14;
constexpr std::uint16_t kMinimumFSafeAddress = 1;
constexpr std::uint16_t kMaximumFSafeAddress = 65534;
constexpr std::uint16_t kMinimumFWatchdogMs = 10;
constexpr std::uint16_t kMaximumFWatchdogMs = 65535;

std::uint8_t crc_length_to_parameter_code(CrcLength length) noexcept;
CrcLength crc_length_from_parameter_code(std::uint8_t code) noexcept;

Status validate_parameter_block(const FParameterBlock& block) noexcept;
bool addresses_conflict(std::uint16_t source_add,
                        std::uint16_t dest_add) noexcept;

std::vector<std::uint8_t> encode_parameter_prefix(const FParameterBlock& block);
std::uint16_t calculate_f_par_crc(const FParameterBlock& block);

// When seal is true, f_par_crc is calculated over the prefix and appended.
std::vector<std::uint8_t> encode_parameter_block(const FParameterBlock& block,
                                                 bool seal = true);

struct DecodedParameterBlock {
    FParameterBlock block{};
    Status status;
};

DecodedParameterBlock decode_parameter_block(const std::vector<std::uint8_t>& bytes);

// Enforces unique F-address ownership for one PROFIsafe island/process.
class AddressRegistry {
public:
    Status claim(std::uint16_t source_add,
                 std::uint16_t dest_add,
                 const std::string& owner);
    void release_owner(const std::string& owner) noexcept;
    void clear() noexcept;
    std::size_t claim_count() const noexcept;

private:
    struct Claim {
        std::uint16_t source_add;
        std::uint16_t dest_add;
        std::string owner;
    };

    std::vector<Claim> claims_;
};

} // namespace profisafe::v26
