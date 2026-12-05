#include "udif_guard/udif_guard.hpp"

#include <cstring>

#include "codec.hpp"

namespace udif_guard {

KolyTrailer read_koly_trailer(const std::uint8_t* image, std::size_t size) {
    KolyTrailer koly;
    if (image == nullptr || size < kKolyTrailerSize) {
        return koly;
    }

    koly.present = true;
    koly.trailer_offset = size - kKolyTrailerSize;
    const std::uint8_t* p = image + koly.trailer_offset;

    koly.magic = codec::be32(p + 0);
    koly.version = codec::be32(p + 4);
    koly.header_size = codec::be32(p + 8);
    koly.flags = codec::be32(p + 12);
    koly.running_data_fork_offset = codec::be64(p + 16);
    koly.data_fork_offset = codec::be64(p + 24);
    koly.data_fork_length = codec::be64(p + 32);
    koly.rsrc_fork_offset = codec::be64(p + 40);
    koly.rsrc_fork_length = codec::be64(p + 48);
    koly.segment_number = codec::be32(p + 56);
    koly.segment_count = codec::be32(p + 60);
    std::memcpy(koly.segment_id, p + 64, sizeof(koly.segment_id));

    koly.data_checksum_type = codec::be32(p + 80);
    koly.data_checksum_size = codec::be32(p + 84);
    std::memcpy(koly.data_checksum, p + 88, sizeof(koly.data_checksum));

    koly.rsrc_checksum_type = codec::be32(p + 216);
    koly.rsrc_checksum_size = codec::be32(p + 220);
    std::memcpy(koly.rsrc_checksum, p + 224, sizeof(koly.rsrc_checksum));

    koly.xml_offset = codec::be64(p + 352);
    koly.xml_length = codec::be64(p + 360);
    koly.reserved1 = codec::be64(p + 368);

    koly.checksum_type = codec::be32(p + 376);
    koly.checksum_size = codec::be32(p + 380);
    std::memcpy(koly.checksum, p + 384, sizeof(koly.checksum));

    // Task-contract global SectorCount lives in the reserved u64 slot.
    koly.sector_count = koly.reserved1;
    return koly;
}

}  // namespace udif_guard
