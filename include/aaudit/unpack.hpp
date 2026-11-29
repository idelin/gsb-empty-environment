#ifndef AAUDIT_UNPACK_HPP
#define AAUDIT_UNPACK_HPP

#include "aaudit/common.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aaudit {

// Values match the aa_unpack enum used by the AppArmor kernel interface.
enum class Tag : std::uint8_t {
    U8 = 0,
    U16 = 1,
    U32 = 2,
    U64 = 3,
    Name = 4,
    String = 5,
    Blob = 6,
    Struct = 7,
    StructEnd = 8,
    List = 9,
    ListEnd = 10,
};

inline constexpr std::uint8_t AA_U8 = static_cast<std::uint8_t>(Tag::U8);
inline constexpr std::uint8_t AA_U16 = static_cast<std::uint8_t>(Tag::U16);
inline constexpr std::uint8_t AA_U32 = static_cast<std::uint8_t>(Tag::U32);
inline constexpr std::uint8_t AA_U64 = static_cast<std::uint8_t>(Tag::U64);
inline constexpr std::uint8_t AA_NAME = static_cast<std::uint8_t>(Tag::Name);
inline constexpr std::uint8_t AA_STRING = static_cast<std::uint8_t>(Tag::String);
inline constexpr std::uint8_t AA_BLOB = static_cast<std::uint8_t>(Tag::Blob);
inline constexpr std::uint8_t AA_STRUCT = static_cast<std::uint8_t>(Tag::Struct);
inline constexpr std::uint8_t AA_STRUCTEND = static_cast<std::uint8_t>(Tag::StructEnd);
inline constexpr std::uint8_t AA_LIST = static_cast<std::uint8_t>(Tag::List);
inline constexpr std::uint8_t AA_LISTEND = static_cast<std::uint8_t>(Tag::ListEnd);

struct UnpackedValue {
    Tag tag = Tag::U8;
    std::string name;
    std::uint64_t scalar = 0;
    std::string text;
    std::vector<std::uint8_t> blob;
    std::vector<UnpackedValue> children;
    std::size_t offset = 0;

    bool is_container() const noexcept {
        return tag == Tag::Struct || tag == Tag::List;
    }
};

struct UnpackedDocument {
    std::vector<UnpackedValue> values;
    std::size_t consumed = 0;
};

struct UnpackOptions {
    Endian endian = Endian::Big;
    std::size_t max_depth = 64;
    std::size_t max_elements = 1000000;
    std::size_t max_blob_bytes = 64U * 1024U * 1024U;
    std::size_t max_name_bytes = 4096;
    std::size_t max_string_bytes = 1024U * 1024U;
    bool require_nul_terminated_names = true;
};

Status unpack(ByteView input, const UnpackOptions& options, UnpackedDocument& document);

class UnpackWriter {
public:
    explicit UnpackWriter(Endian endian = Endian::Big) : endian_(endian) {}

    UnpackWriter& name(std::string_view value);

    UnpackWriter& u8(std::string_view name, std::uint8_t value);
    UnpackWriter& u16(std::string_view name, std::uint16_t value);
    UnpackWriter& u32(std::string_view name, std::uint32_t value);
    UnpackWriter& u64(std::string_view name, std::uint64_t value);

    UnpackWriter& string(std::string_view name, std::string_view value);
    UnpackWriter& blob(std::string_view name, ByteView value);

    UnpackWriter& begin_struct(std::string_view name = {});
    UnpackWriter& end_struct();
    UnpackWriter& begin_list(std::string_view name = {});
    UnpackWriter& end_list();

    const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }
    std::vector<std::uint8_t>& bytes() noexcept { return bytes_; }

private:
    void put_tag(Tag tag);
    void put_u16(std::uint16_t value);
    void put_u32(std::uint32_t value);
    void put_u64(std::uint64_t value);
    void put_bytes(ByteView value);
    void put_name_if_present(std::string_view name);

    Endian endian_;
    std::vector<std::uint8_t> bytes_;
    std::vector<Tag> open_tags_;
};

std::vector<const UnpackedValue*> collect_blobs(const UnpackedDocument& document);

}  // namespace aaudit

#endif
