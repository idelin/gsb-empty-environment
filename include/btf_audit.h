#ifndef BTF_AUDIT_H
#define BTF_AUDIT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace btf_audit {

enum class Status : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    ImageTooSmall,
    BadMagic,
    UnsupportedVersion,
    NonZeroFlags,
    InvalidHeaderLength,
    MisalignedSection,
    SectionOutOfBounds,
    SectionOverlap,
    EmptyStringTable,
    MissingStringTerminator,
    InvalidStringOffset,
    TruncatedType,
    TruncatedTypePayload,
    UnsupportedTypeKind,
    ReservedInfoBits,
    InvalidTypePayload,
    InvalidTypeReference,
    VoidTypeReference,
    InvalidIntBits,
    IntegerBitOverflow,
    ValueDependencyCycle,
    UnsizedType,
    SizeOverflow,
    StructLayoutError,
    DatasecOverlap,
    DatasecBounds,
};

struct AuditResult {
    Status status = Status::Ok;
    std::size_t error_offset = 0;
    std::string message;
    std::size_t type_count = 0;

    [[nodiscard]] bool ok() const noexcept { return status == Status::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

[[nodiscard]] const char* status_name(Status status) noexcept;

// Validates an untrusted little-endian BTF image before it is passed to
// bpf(BPF_BTF_LOAD). The image is borrowed and must remain alive for the call.
[[nodiscard]] AuditResult audit(const std::uint8_t* image,
                                std::size_t image_size);

[[nodiscard]] inline AuditResult audit(const std::vector<std::uint8_t>& image)
{
    return audit(image.data(), image.size());
}

}  // namespace btf_audit

#endif  // BTF_AUDIT_H
