#include "profisafe_v26/parameters.hpp"

#include <algorithm>

namespace profisafe::v26 {
namespace {

void put_u16_be(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void put_u32_be(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

std::uint16_t get_u16_be(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8) |
                                      static_cast<std::uint16_t>(bytes[offset + 1]));
}

std::uint32_t get_u32_be(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
           static_cast<std::uint32_t>(bytes[offset + 3]);
}

} // namespace

std::uint8_t crc_length_to_parameter_code(CrcLength length) noexcept {
    return length == CrcLength::Crc32 ? 2U : 0U;
}

CrcLength crc_length_from_parameter_code(std::uint8_t code) noexcept {
    return code == 2U ? CrcLength::Crc32 : CrcLength::Crc24;
}

Status validate_parameter_block(const FParameterBlock& block) noexcept {
    if (block.f_par_version != 1U) {
        return make_status(ResultCode::InvalidParameter,
                           "F_Par_Version must be 1 for PROFIsafe V2.6");
    }
    if (block.f_block_id > 1U) {
        return make_status(ResultCode::InvalidParameter,
                           "F_Block_ID must be 0 or 1");
    }
    const auto sil = static_cast<std::uint8_t>(block.f_sil);
    if (sil > 3U) {
        return make_status(ResultCode::InvalidParameter, "F_SIL encoding is out of range");
    }
    if (block.f_crc_length != CrcLength::Crc24 &&
        block.f_crc_length != CrcLength::Crc32) {
        return make_status(ResultCode::UnsupportedCrcLength,
                           "Only 3-byte CRC24 and 4-byte CRC32 are supported");
    }
    if (block.f_source_add < kMinimumFSafeAddress ||
        block.f_source_add > kMaximumFSafeAddress ||
        block.f_dest_add < kMinimumFSafeAddress ||
        block.f_dest_add > kMaximumFSafeAddress) {
        return make_status(ResultCode::InvalidParameter,
                           "F_Source_Add and F_Dest_Add must be in 1..65534");
    }
    if (addresses_conflict(block.f_source_add, block.f_dest_add)) {
        return make_status(ResultCode::AddressConflict,
                           "F_Source_Add and F_Dest_Add must not be equal");
    }
    if (block.f_wd_time_ms < kMinimumFWatchdogMs ||
        block.f_wd_time_ms > kMaximumFWatchdogMs) {
        return make_status(ResultCode::InvalidParameter,
                           "F_WD_Time must be in 10..65535 ms");
    }
    return Status{};
}

bool addresses_conflict(std::uint16_t source_add, std::uint16_t dest_add) noexcept {
    return source_add == dest_add;
}

std::vector<std::uint8_t> encode_parameter_prefix(const FParameterBlock& block) {
    std::vector<std::uint8_t> out;
    out.reserve(kFParameterWithIParSize);

    std::uint8_t flag1 = 0U;
    flag1 |= static_cast<std::uint8_t>(block.f_sil) & 0x03U;
    flag1 |= static_cast<std::uint8_t>(crc_length_to_parameter_code(block.f_crc_length))
             << 2;
    if (block.f_check_i_par) {
        flag1 |= 0x10U;
    }
    if (block.f_crc_seed) {
        flag1 |= 0x20U;
    }
    if (block.f_block_id == 1U) {
        flag1 |= 0x40U; // F_iPar_CRC present
    }

    std::uint8_t flag2 = 0U;
    flag2 |= block.f_par_version & 0x0FU;
    flag2 |= static_cast<std::uint8_t>((block.f_block_id & 0x07U) << 4);

    out.push_back(flag1);
    out.push_back(flag2);
    put_u16_be(out, block.f_source_add);
    put_u16_be(out, block.f_dest_add);
    put_u16_be(out, block.f_wd_time_ms);
    if (block.f_block_id == 1U) {
        put_u32_be(out, block.f_i_par_crc);
    }
    return out;
}

std::uint16_t calculate_f_par_crc(const FParameterBlock& block) {
    const std::vector<std::uint8_t> prefix = encode_parameter_prefix(block);
    return crc16_f_par(prefix);
}

std::vector<std::uint8_t> encode_parameter_block(const FParameterBlock& block, bool seal) {
    FParameterBlock sealed = block;
    if (seal) {
        sealed.f_par_crc = calculate_f_par_crc(sealed);
    }

    std::vector<std::uint8_t> out = encode_parameter_prefix(sealed);
    put_u16_be(out, sealed.f_par_crc);
    return out;
}

DecodedParameterBlock decode_parameter_block(const std::vector<std::uint8_t>& bytes) {
    DecodedParameterBlock decoded;
    if (bytes.size() < kFParameterBasicSize) {
        decoded.status = make_status(ResultCode::TruncatedFrame,
                                      "F-Parameter record is shorter than 10 octets");
        return decoded;
    }
    if (bytes.size() != kFParameterBasicSize &&
        bytes.size() != kFParameterWithIParSize) {
        decoded.status = make_status(ResultCode::TruncatedFrame,
                                     "F-Parameter record has an unsupported length");
        return decoded;
    }

    const std::uint8_t flag1 = bytes[0];
    const std::uint8_t flag2 = bytes[1];
    const std::uint8_t sil_raw = static_cast<std::uint8_t>(flag1 & 0x03U);
    const std::uint8_t crc_code = static_cast<std::uint8_t>((flag1 >> 2) & 0x03U);
    const bool ipar_flag = (flag1 & 0x40U) != 0U;
    const std::uint8_t par_version = static_cast<std::uint8_t>(flag2 & 0x0FU);
    const std::uint8_t block_id = static_cast<std::uint8_t>((flag2 >> 4) & 0x07U);
    const bool has_i_par_crc = bytes.size() == kFParameterWithIParSize;
    const std::size_t par_crc_offset = has_i_par_crc ? 12U : 8U;

    if (sil_raw > 3U) {
        decoded.status = make_status(ResultCode::InvalidParameter, "Invalid F_SIL encoding");
        return decoded;
    }
    if (crc_code != 0U && crc_code != 2U) {
        decoded.status = make_status(ResultCode::UnsupportedCrcLength,
                                     "Legacy 2-byte CRC2 code is not accepted by this V2.6 checker");
        return decoded;
    }
    if (block_id > 1U || (block_id == 1U) != has_i_par_crc || ipar_flag != has_i_par_crc) {
        decoded.status = make_status(ResultCode::InvalidParameter,
                                     "F_Block_ID/F_iPar_CRC presence is inconsistent");
        return decoded;
    }
    if (par_crc_offset + 2U != bytes.size()) {
        decoded.status = make_status(ResultCode::TruncatedFrame,
                                     "F_Par_CRC trailer is missing");
        return decoded;
    }

    FParameterBlock block;
    block.f_check_i_par = (flag1 & 0x10U) != 0U;
    block.f_sil = static_cast<SilLevel>(sil_raw);
    block.f_crc_length = crc_length_from_parameter_code(crc_code);
    block.f_crc_seed = (flag1 & 0x20U) != 0U;
    block.f_block_id = block_id;
    block.f_par_version = par_version;
    block.f_source_add = get_u16_be(bytes, 2U);
    block.f_dest_add = get_u16_be(bytes, 4U);
    block.f_wd_time_ms = get_u16_be(bytes, 6U);
    if (has_i_par_crc) {
        block.f_i_par_crc = get_u32_be(bytes, 8U);
    }
    block.f_par_crc = get_u16_be(bytes, par_crc_offset);

    Status validation = validate_parameter_block(block);
    if (!validation.ok()) {
        decoded.block = block;
        decoded.status = validation;
        return decoded;
    }

    const std::uint16_t expected_par_crc =
        crc16_f_par(bytes.data(), par_crc_offset);
    if (expected_par_crc != block.f_par_crc) {
        decoded.block = block;
        decoded.status = make_status(ResultCode::ParameterCrcMismatch,
                                     "F_Par_CRC (CRC-16/0x4EAB) verification failed");
        return decoded;
    }

    decoded.block = block;
    decoded.status = Status{};
    return decoded;
}

Status AddressRegistry::claim(std::uint16_t source_add,
                               std::uint16_t dest_add,
                               const std::string& owner) {
    if (source_add < kMinimumFSafeAddress || source_add > kMaximumFSafeAddress ||
        dest_add < kMinimumFSafeAddress || dest_add > kMaximumFSafeAddress ||
        addresses_conflict(source_add, dest_add)) {
        return make_status(ResultCode::AddressConflict,
                           "Invalid or equal F source/destination addresses");
    }

    for (const Claim& claim : claims_) {
        if (claim.owner == owner && claim.source_add == source_add &&
            claim.dest_add == dest_add) {
            return Status{};
        }
        if (claim.owner != owner) {
            if (claim.source_add == source_add || claim.dest_add == dest_add) {
                return make_status(ResultCode::AddressConflict,
                                   "F-address is already owned by another session");
            }
            if (claim.dest_add == source_add || claim.source_add == dest_add) {
                return make_status(ResultCode::AddressConflict,
                                   "F-address role conflict between source and destination");
            }
        }
    }

    claims_.push_back(Claim{source_add, dest_add, owner});
    return Status{};
}

void AddressRegistry::release_owner(const std::string& owner) noexcept {
    claims_.erase(std::remove_if(claims_.begin(), claims_.end(),
                                [&owner](const Claim& claim) {
                                    return claim.owner == owner;
                                }),
                  claims_.end());
}

void AddressRegistry::clear() noexcept {
    claims_.clear();
}

std::size_t AddressRegistry::claim_count() const noexcept {
    return claims_.size();
}

} // namespace profisafe::v26
