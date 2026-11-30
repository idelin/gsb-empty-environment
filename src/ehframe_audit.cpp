#include "ehframe_audit.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ehframe {
namespace {

constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();
constexpr std::uint64_t kMaxI64 =
    static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
constexpr std::uint64_t kI64Magnitude =
    static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1U;
constexpr std::size_t kMaxX86_64DwarfRegister = 66;
constexpr std::size_t kMaxX86_64CfaRegister = 16;

constexpr std::uint8_t kDwEhPeOmit = 0xff;
constexpr std::uint8_t kDwEhPeAbsptr = 0x00;
constexpr std::uint8_t kDwEhPeUleb128 = 0x01;
constexpr std::uint8_t kDwEhPeUdata2 = 0x02;
constexpr std::uint8_t kDwEhPeUdata4 = 0x03;
constexpr std::uint8_t kDwEhPeUdata8 = 0x04;
constexpr std::uint8_t kDwEhPeSleb128 = 0x09;
constexpr std::uint8_t kDwEhPeSdata2 = 0x0a;
constexpr std::uint8_t kDwEhPeSdata4 = 0x0b;
constexpr std::uint8_t kDwEhPeSdata8 = 0x0c;
constexpr std::uint8_t kDwEhPePcrel = 0x10;
constexpr std::uint8_t kDwEhPeAligned = 0x50;
constexpr std::uint8_t kDwEhPeIndirect = 0x80;

constexpr std::uint8_t kDwCfaAdvanceLoc = 0x40;
constexpr std::uint8_t kDwCfaOffset = 0x80;
constexpr std::uint8_t kDwCfaRestore = 0xc0;

constexpr std::uint8_t kDwOpAddr = 0x03;
constexpr std::uint8_t kDwOpDeref = 0x06;
constexpr std::uint8_t kDwOpConst1u = 0x08;
constexpr std::uint8_t kDwOpConst1s = 0x09;
constexpr std::uint8_t kDwOpConst2u = 0x0a;
constexpr std::uint8_t kDwOpConst2s = 0x0b;
constexpr std::uint8_t kDwOpConst4u = 0x0c;
constexpr std::uint8_t kDwOpConst4s = 0x0d;
constexpr std::uint8_t kDwOpConst8u = 0x0e;
constexpr std::uint8_t kDwOpConst8s = 0x0f;
constexpr std::uint8_t kDwOpConstu = 0x10;
constexpr std::uint8_t kDwOpConsts = 0x11;
constexpr std::uint8_t kDwOpDup = 0x12;
constexpr std::uint8_t kDwOpDrop = 0x13;
constexpr std::uint8_t kDwOpOver = 0x14;
constexpr std::uint8_t kDwOpPick = 0x15;
constexpr std::uint8_t kDwOpSwap = 0x16;
constexpr std::uint8_t kDwOpRot = 0x17;
constexpr std::uint8_t kDwOpXderef = 0x18;
constexpr std::uint8_t kDwOpAbs = 0x19;
constexpr std::uint8_t kDwOpAnd = 0x1a;
constexpr std::uint8_t kDwOpDiv = 0x1b;
constexpr std::uint8_t kDwOpMinus = 0x1c;
constexpr std::uint8_t kDwOpMod = 0x1d;
constexpr std::uint8_t kDwOpMul = 0x1e;
constexpr std::uint8_t kDwOpNeg = 0x1f;
constexpr std::uint8_t kDwOpNot = 0x20;
constexpr std::uint8_t kDwOpOr = 0x21;
constexpr std::uint8_t kDwOpPlus = 0x22;
constexpr std::uint8_t kDwOpPlusUconst = 0x23;
constexpr std::uint8_t kDwOpShl = 0x24;
constexpr std::uint8_t kDwOpShr = 0x25;
constexpr std::uint8_t kDwOpShra = 0x26;
constexpr std::uint8_t kDwOpXor = 0x27;
constexpr std::uint8_t kDwOpBra = 0x28;
constexpr std::uint8_t kDwOpEq = 0x29;
constexpr std::uint8_t kDwOpGe = 0x2a;
constexpr std::uint8_t kDwOpGt = 0x2b;
constexpr std::uint8_t kDwOpLe = 0x2c;
constexpr std::uint8_t kDwOpLt = 0x2d;
constexpr std::uint8_t kDwOpNe = 0x2e;
constexpr std::uint8_t kDwOpSkip = 0x2f;
constexpr std::uint8_t kDwOpLit0 = 0x30;
constexpr std::uint8_t kDwOpLit31 = 0x4f;
constexpr std::uint8_t kDwOpReg0 = 0x50;
constexpr std::uint8_t kDwOpReg31 = 0x6f;
constexpr std::uint8_t kDwOpBreg0 = 0x70;
constexpr std::uint8_t kDwOpBreg31 = 0x8f;
constexpr std::uint8_t kDwOpRegx = 0x90;
constexpr std::uint8_t kDwOpFbreg = 0x91;
constexpr std::uint8_t kDwOpBregx = 0x92;
constexpr std::uint8_t kDwOpPiece = 0x93;
constexpr std::uint8_t kDwOpDerefSize = 0x94;
constexpr std::uint8_t kDwOpXderefSize = 0x95;
constexpr std::uint8_t kDwOpNop = 0x96;
constexpr std::uint8_t kDwOpPushObjectAddress = 0x97;
constexpr std::uint8_t kDwOpCall2 = 0x98;
constexpr std::uint8_t kDwOpCall4 = 0x99;
constexpr std::uint8_t kDwOpCallRef = 0x9a;
constexpr std::uint8_t kDwOpFormTlsAddress = 0x9b;
constexpr std::uint8_t kDwOpCallFrameCfa = 0x9c;
constexpr std::uint8_t kDwOpBitPiece = 0x9d;
constexpr std::uint8_t kDwOpImplicitValue = 0x9e;
constexpr std::uint8_t kDwOpStackValue = 0x9f;
constexpr std::uint8_t kDwOpImplicitPointer = 0xa0;
constexpr std::uint8_t kDwOpAddrx = 0xa1;
constexpr std::uint8_t kDwOpConstx = 0xa2;
constexpr std::uint8_t kDwOpEntryValue = 0xa3;
constexpr std::uint8_t kDwOpConstType = 0xa4;
constexpr std::uint8_t kDwOpRegvalType = 0xa5;
constexpr std::uint8_t kDwOpDerefType = 0xa6;
constexpr std::uint8_t kDwOpConvert = 0xa8;
constexpr std::uint8_t kDwOpReinterpret = 0xa9;
constexpr std::uint8_t kDwOpGnuPushTlsAddress = 0xe0;
constexpr std::uint8_t kDwOpGnuUninit = 0xf0;
constexpr std::uint8_t kDwOpGnuImplicitPointer = 0xf2;
constexpr std::uint8_t kDwOpGnuEntryValue = 0xf3;
constexpr std::uint8_t kDwOpGnuConstType = 0xf4;
constexpr std::uint8_t kDwOpGnuRegvalType = 0xf5;
constexpr std::uint8_t kDwOpGnuDerefType = 0xf6;
constexpr std::uint8_t kDwOpGnuConvert = 0xf7;
constexpr std::uint8_t kDwOpGnuReinterpret = 0xf9;

int64_t bits_to_signed(std::uint64_t bits) {
    if (bits <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return static_cast<std::int64_t>(bits);
    }
    const std::uint64_t magnitude = (~bits) + 1U;
    if (magnitude == kI64Magnitude) {
        return std::numeric_limits<std::int64_t>::min();
    }
    return -static_cast<std::int64_t>(magnitude);
}

std::int64_t sign_extend(std::uint64_t value, unsigned width) {
    const std::uint64_t mask = (std::uint64_t{1} << width) - 1U;
    const std::uint64_t truncated = value & mask;
    const std::uint64_t sign = std::uint64_t{1} << (width - 1U);
    if ((truncated & sign) == 0U) {
        return static_cast<std::int64_t>(truncated);
    }
    const std::uint64_t magnitude = ((~truncated) + 1U) & mask;
    return -static_cast<std::int64_t>(magnitude);
}

struct Context {
    const std::uint8_t* data;
    std::size_t size;
    Limits limits;
    AuditReport report;
    bool failed = false;

    bool fail(ErrorCode code, std::uint64_t offset, std::string detail) {
        if (!failed) {
            report.diagnostics.push_back(Diagnostic{code, offset, std::move(detail)});
            failed = true;
        }
        return false;
    }
};

struct ReaderError {
    ErrorCode code = ErrorCode::none;
    std::uint64_t offset = 0;
    std::string detail;
};

class Reader {
public:
    Reader(const std::uint8_t* data, std::uint64_t size, std::uint64_t position,
           std::uint64_t limit)
        : data_(data), size_(size), position_(position), limit_(limit) {
        if (position_ > size_) {
            position_ = size_;
        }
        if (limit_ > size_) {
            limit_ = size_;
        }
        if (limit_ < position_) {
            limit_ = position_;
        }
    }

    const std::uint8_t* data() const noexcept { return data_; }
    std::uint64_t size() const noexcept { return size_; }
    std::uint64_t position() const noexcept { return position_; }
    std::uint64_t limit() const noexcept { return limit_; }
    bool failed() const noexcept { return error_.code != ErrorCode::none; }
    const ReaderError& error() const noexcept { return error_; }
    bool at_end() const noexcept { return position_ >= limit_; }
    std::uint64_t remaining() const noexcept { return limit_ - position_; }

    bool seek(std::uint64_t position) {
        if (position > limit_) {
            return fail(ErrorCode::truncated, position_, "seek exceeds bounded reader");
        }
        position_ = position;
        return true;
    }

    bool skip(std::uint64_t count) {
        if (count > remaining()) {
            return fail(ErrorCode::truncated, position_, "encoded data extends past record");
        }
        position_ += count;
        return true;
    }

    bool align(std::uint64_t alignment) {
        if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
            return fail(ErrorCode::invalid_pointer_encoding, position_,
                        "encoded pointer has invalid alignment");
        }
        const std::uint64_t remainder = position_ % alignment;
        if (remainder == 0U) {
            return true;
        }
        return skip(alignment - remainder);
    }

    bool read_u8(std::uint8_t& value) {
        if (remaining() < 1U) {
            return fail(ErrorCode::truncated, position_, "truncated byte");
        }
        value = data_[position_];
        ++position_;
        return true;
    }

    bool read_u16(std::uint16_t& value) {
        if (remaining() < 2U) {
            return fail(ErrorCode::truncated, position_, "truncated 16-bit value");
        }
        value = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(data_[position_]) |
            (static_cast<std::uint16_t>(data_[position_ + 1U]) << 8U));
        position_ += 2U;
        return true;
    }

    bool read_u32(std::uint32_t& value) {
        if (remaining() < 4U) {
            return fail(ErrorCode::truncated, position_, "truncated 32-bit value");
        }
        value = static_cast<std::uint32_t>(data_[position_]) |
                (static_cast<std::uint32_t>(data_[position_ + 1U]) << 8U) |
                (static_cast<std::uint32_t>(data_[position_ + 2U]) << 16U) |
                (static_cast<std::uint32_t>(data_[position_ + 3U]) << 24U);
        position_ += 4U;
        return true;
    }

    bool read_u64(std::uint64_t& value) {
        if (remaining() < 8U) {
            return fail(ErrorCode::truncated, position_, "truncated 64-bit value");
        }
        value = 0;
        for (unsigned index = 0; index < 8U; ++index) {
            value |= static_cast<std::uint64_t>(data_[position_ + index])
                     << (index * 8U);
        }
        position_ += 8U;
        return true;
    }

    bool read_uleb(std::uint64_t& value) {
        const std::uint64_t start = position_;
        std::uint64_t result = 0;
        for (unsigned index = 0; index < 10U; ++index) {
            std::uint8_t byte = 0;
            if (!read_u8(byte)) {
                return false;
            }
            if (index == 9U) {
                if ((byte & 0x80U) != 0U || (byte & 0x7eU) != 0U) {
                    return fail(ErrorCode::invalid_leb128, start,
                                "ULEB128 exceeds 64 bits or 10 bytes");
                }
                result |= static_cast<std::uint64_t>(byte & 0x01U) << 63U;
                value = result;
                return true;
            }
            const unsigned shift = index * 7U;
            result |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
            if ((byte & 0x80U) == 0U) {
                value = result;
                return true;
            }
        }
        return fail(ErrorCode::invalid_leb128, start, "ULEB128 exceeds 10 bytes");
    }

    bool read_sleb(std::int64_t& value) {
        const std::uint64_t start = position_;
        std::uint64_t bits = 0;
        for (unsigned index = 0; index < 10U; ++index) {
            std::uint8_t byte = 0;
            if (!read_u8(byte)) {
                return false;
            }
            if (index == 9U) {
                if ((byte & 0x80U) != 0U || (byte != 0x00U && byte != 0x7fU)) {
                    return fail(ErrorCode::invalid_leb128, start,
                                "SLEB128 exceeds 64 bits or 10 bytes");
                }
                bits |= static_cast<std::uint64_t>(byte & 0x01U) << 63U;
                value = bits_to_signed(bits);
                return true;
            }
            const unsigned shift = index * 7U;
            bits |= static_cast<std::uint64_t>(byte & 0x7fU) << shift;
            if ((byte & 0x80U) == 0U) {
                if ((byte & 0x40U) != 0U) {
                    const unsigned used = shift + 7U;
                    if (used < 64U) {
                        bits |= ~std::uint64_t{0} << used;
                    }
                }
                value = bits_to_signed(bits);
                return true;
            }
        }
        return fail(ErrorCode::invalid_leb128, start, "SLEB128 exceeds 10 bytes");
    }

private:
    bool fail(ErrorCode code, std::uint64_t offset, std::string detail) {
        if (!failed()) {
            error_ = ReaderError{code, offset, std::move(detail)};
        }
        return false;
    }

    const std::uint8_t* data_;
    std::uint64_t size_;
    std::uint64_t position_;
    std::uint64_t limit_;
    ReaderError error_;
};

bool propagate(Context& context, const Reader& reader) {
    const ReaderError& error = reader.error();
    return context.fail(error.code, error.offset, error.detail);
}

bool checked_add_u64(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
    if (left > kMaxU64 - right) {
        return false;
    }
    result = left + right;
    return true;
}

bool checked_mul_u64(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
    if (left != 0U && right > kMaxU64 / left) {
        return false;
    }
    result = left * right;
    return true;
}

bool checked_add_i64(std::int64_t left, std::int64_t right, std::int64_t& result) {
    const std::int64_t min_value = std::numeric_limits<std::int64_t>::min();
    const std::int64_t max_value = std::numeric_limits<std::int64_t>::max();
    if ((right > 0 && left > max_value - right) ||
        (right < 0 && left < min_value - right)) {
        return false;
    }
    result = left + right;
    return true;
}

bool checked_mul_i64(std::int64_t left, std::int64_t right, std::int64_t& result) {
    const std::int64_t min_value = std::numeric_limits<std::int64_t>::min();
    const std::int64_t max_value = std::numeric_limits<std::int64_t>::max();
    if (left > 0) {
        if (right > 0) {
            if (left > max_value / right) {
                return false;
            }
        } else if (right < 0) {
            if (right < min_value / left) {
                return false;
            }
        }
    } else if (left < 0) {
        if (right > 0) {
            if (left < min_value / right) {
                return false;
            }
        } else if (right < 0) {
            if (left != 0 && right < max_value / left) {
                return false;
            }
        }
    }
    result = left * right;
    return true;
}

bool multiply_uleb_by_signed(std::uint64_t value, std::int64_t factor,
                             std::int64_t& result) {
    if (value == 0U || factor == 0) {
        result = 0;
        return true;
    }
    if (value > kI64Magnitude) {
        return false;
    }
    if (factor > 0) {
        const std::uint64_t positive_factor = static_cast<std::uint64_t>(factor);
        if (value > kMaxI64 / positive_factor) {
            return false;
        }
        result = static_cast<std::int64_t>(value * positive_factor);
        return true;
    }
    const std::uint64_t factor_magnitude =
        std::uint64_t{0} - static_cast<std::uint64_t>(factor);
    if (value > kI64Magnitude / factor_magnitude) {
        return false;
    }
    const std::uint64_t magnitude = value * factor_magnitude;
    if (magnitude == kI64Magnitude) {
        result = std::numeric_limits<std::int64_t>::min();
    } else {
        result = -static_cast<std::int64_t>(magnitude);
    }
    return true;
}

bool checked_negate_i64(std::int64_t value, std::int64_t& result) {
    if (value == std::numeric_limits<std::int64_t>::min()) {
        return false;
    }
    result = -value;
    return true;
}

bool register_in_range(Context& context, std::uint64_t reg, std::uint64_t offset,
                       bool cfa_base) {
    const std::size_t limit = cfa_base ? kMaxX86_64CfaRegister : kMaxX86_64DwarfRegister;
    if (reg > static_cast<std::uint64_t>(limit)) {
        return context.fail(ErrorCode::invalid_register, offset,
                            "register " + std::to_string(reg) +
                                " is outside the x86-64 DWARF register set");
    }
    return true;
}

bool valid_pointer_encoding(Context& context, std::uint8_t encoding,
                            std::uint64_t offset, bool allow_omit) {
    if (encoding == kDwEhPeOmit) {
        if (allow_omit) {
            return true;
        }
        return context.fail(ErrorCode::invalid_pointer_encoding, offset,
                            "DW_EH_PE_omit is not valid here");
    }
    const std::uint8_t format = static_cast<std::uint8_t>(encoding & 0x0fU);
    const std::uint8_t application = static_cast<std::uint8_t>(encoding & 0x70U);
    bool valid_format = false;
    switch (format) {
        case kDwEhPeAbsptr:
        case kDwEhPeUleb128:
        case kDwEhPeUdata2:
        case kDwEhPeUdata4:
        case kDwEhPeUdata8:
        case kDwEhPeSleb128:
        case kDwEhPeSdata2:
        case kDwEhPeSdata4:
        case kDwEhPeSdata8:
            valid_format = true;
            break;
        default:
            valid_format = false;
            break;
    }
    if (!valid_format) {
        return context.fail(ErrorCode::invalid_pointer_encoding, offset,
                            "unsupported DW_EH_PE data format");
    }
    if (application != 0x00U && application != kDwEhPePcrel &&
        application != 0x20U && application != 0x30U &&
        application != 0x40U && application != kDwEhPeAligned) {
        return context.fail(ErrorCode::invalid_pointer_encoding, offset,
                            "unsupported DW_EH_PE application");
    }
    (void)kDwEhPeIndirect;
    return true;
}

struct DecodedPointer {
    std::uint64_t raw = 0;
    std::uint64_t value = 0;
    std::uint64_t encoded_at = 0;
    bool absolute = false;
    bool is_signed = false;
    std::int64_t signed_value = 0;
};

bool read_signed_pointer_value(Context& context, Reader& reader, std::uint8_t format,
                               std::uint8_t address_size, DecodedPointer& decoded) {
    switch (format) {
        case kDwEhPeAbsptr:
            if (address_size != 8U) {
                return context.fail(ErrorCode::unsupported_address_size,
                                    reader.position(),
                                    "ELF64 encoded pointer requires address size 8");
            }
            if (!reader.read_u64(decoded.raw)) {
                return propagate(context, reader);
            }
            break;
        case kDwEhPeUleb128:
            if (!reader.read_uleb(decoded.raw)) {
                return propagate(context, reader);
            }
            break;
        case kDwEhPeUdata2: {
            std::uint16_t value = 0;
            if (!reader.read_u16(value)) {
                return propagate(context, reader);
            }
            decoded.raw = static_cast<std::uint64_t>(value);
            break;
        }
        case kDwEhPeUdata4: {
            std::uint32_t value = 0;
            if (!reader.read_u32(value)) {
                return propagate(context, reader);
            }
            decoded.raw = static_cast<std::uint64_t>(value);
            break;
        }
        case kDwEhPeUdata8:
            if (!reader.read_u64(decoded.raw)) {
                return propagate(context, reader);
            }
            break;
        case kDwEhPeSleb128: {
            std::int64_t value = 0;
            if (!reader.read_sleb(value)) {
                return propagate(context, reader);
            }
            decoded.is_signed = true;
            decoded.signed_value = value;
            decoded.raw = static_cast<std::uint64_t>(value);
            break;
        }
        case kDwEhPeSdata2: {
            std::uint16_t value = 0;
            if (!reader.read_u16(value)) {
                return propagate(context, reader);
            }
            decoded.is_signed = true;
            decoded.signed_value = sign_extend(static_cast<std::uint64_t>(value), 16U);
            decoded.raw = static_cast<std::uint64_t>(decoded.signed_value);
            break;
        }
        case kDwEhPeSdata4: {
            std::uint32_t value = 0;
            if (!reader.read_u32(value)) {
                return propagate(context, reader);
            }
            decoded.is_signed = true;
            decoded.signed_value = sign_extend(static_cast<std::uint64_t>(value), 32U);
            decoded.raw = static_cast<std::uint64_t>(decoded.signed_value);
            break;
        }
        case kDwEhPeSdata8: {
            std::uint64_t value = 0;
            if (!reader.read_u64(value)) {
                return propagate(context, reader);
            }
            decoded.is_signed = true;
            decoded.signed_value = bits_to_signed(value);
            decoded.raw = value;
            break;
        }
        default:
            return context.fail(ErrorCode::invalid_pointer_encoding, reader.position(),
                                "unsupported DW_EH_PE data format");
    }
    return true;
}

bool decode_pointer(Context& context, Reader& reader, std::uint8_t encoding,
                    std::uint8_t address_size, DecodedPointer& decoded) {
    if (!valid_pointer_encoding(context, encoding, reader.position(), false)) {
        return false;
    }
    const std::uint8_t format = static_cast<std::uint8_t>(encoding & 0x0fU);
    const std::uint8_t application = static_cast<std::uint8_t>(encoding & 0x70U);
    if (application == kDwEhPeAligned && !reader.align(address_size)) {
        return propagate(context, reader);
    }
    decoded.encoded_at = reader.position();
    if (!read_signed_pointer_value(context, reader, format, address_size, decoded)) {
        return false;
    }
    if (application == kDwEhPePcrel) {
        std::int64_t delta = 0;
        if (decoded.is_signed) {
            delta = decoded.signed_value;
        } else {
            delta = bits_to_signed(decoded.raw);
        }
        if (delta >= 0) {
            const std::uint64_t amount = static_cast<std::uint64_t>(delta);
            if (!checked_add_u64(decoded.encoded_at, amount, decoded.value)) {
                return context.fail(ErrorCode::arithmetic_overflow, decoded.encoded_at,
                                    "PC-relative pointer arithmetic overflow");
            }
        } else {
            const std::uint64_t amount = std::uint64_t{0} - static_cast<std::uint64_t>(delta);
            if (decoded.encoded_at < amount) {
                return context.fail(ErrorCode::arithmetic_overflow, decoded.encoded_at,
                                    "PC-relative pointer underflow");
            }
            decoded.value = decoded.encoded_at - amount;
        }
        decoded.absolute = true;
    } else if (application == 0x00U) {
        decoded.value = decoded.raw;
        decoded.absolute = true;
    } else {
        decoded.value = decoded.raw;
        decoded.absolute = false;
    }
    return true;
}

bool decode_range(Context& context, Reader& reader, std::uint8_t encoding,
                  std::uint8_t address_size, std::uint64_t& range) {
    const std::uint8_t format = static_cast<std::uint8_t>(encoding & 0x0fU);
    DecodedPointer decoded;
    const std::uint8_t range_encoding = format;
    if (!valid_pointer_encoding(context, range_encoding, reader.position(), false)) {
        return false;
    }
    if (!read_signed_pointer_value(context, reader, format, address_size, decoded)) {
        return false;
    }
    if (decoded.is_signed && decoded.signed_value < 0) {
        return context.fail(ErrorCode::invalid_pc_range, reader.position(),
                            "negative FDE address range");
    }
    range = decoded.raw;
    return true;
}

bool add_instructions(Context& context, std::size_t count, std::uint64_t offset) {
    const std::uint64_t limit =
        static_cast<std::uint64_t>(context.limits.max_cfa_instructions);
    const std::uint64_t amount = static_cast<std::uint64_t>(count);
    if (amount > limit || context.report.cfa_instruction_count > limit - amount) {
        return context.fail(ErrorCode::resource_limit, offset,
                            "CFA instruction budget exceeded");
    }
    context.report.cfa_instruction_count += amount;
    return true;
}

enum class ValueKind : std::uint8_t {
    unknown = 0,
    stack,
};

struct AbstractValue {
    ValueKind kind = ValueKind::unknown;
    std::int64_t offset = 0;
    bool constant = false;
    std::uint64_t bits = 0;
};

bool same_value(const AbstractValue& left, const AbstractValue& right) {
    return left.kind == right.kind && left.offset == right.offset &&
           left.constant == right.constant && left.bits == right.bits;
}

AbstractValue merge_value(const AbstractValue& left, const AbstractValue& right) {
    if (same_value(left, right)) {
        return left;
    }
    return AbstractValue{};
}

bool merge_stacks(const std::vector<AbstractValue>& left,
                  const std::vector<AbstractValue>& right,
                  std::vector<AbstractValue>& merged) {
    if (left.size() != right.size()) {
        return false;
    }
    merged.resize(left.size());
    for (std::size_t index = 0; index < left.size(); ++index) {
        merged[index] = merge_value(left[index], right[index]);
    }
    return true;
}

struct ExprInstruction {
    std::uint64_t offset = 0;
    std::uint64_t next = 0;
    std::uint8_t opcode = 0;
    std::uint64_t operand = 0;
    std::int64_t signed_operand = 0;
    std::uint8_t register_number = 0;
    std::uint8_t size = 0;
    std::uint8_t pick = 0;
    std::int64_t branch_target = -1;
};

bool parse_expression_instruction(Context& context, Reader& reader,
                                  ExprInstruction& instruction,
                                  const std::vector<std::uint8_t>& starts) {
    instruction.offset = reader.position();
    std::uint8_t opcode = 0;
    if (!reader.read_u8(opcode)) {
        return propagate(context, reader);
    }
    instruction.opcode = opcode;
    if (opcode >= kDwOpBreg0 && opcode <= kDwOpBreg31) {
        if (!reader.read_sleb(instruction.signed_operand)) {
            return propagate(context, reader);
        }
        instruction.next = reader.position();
        return true;
    }
    switch (opcode) {
        case kDwOpAddr: {
            std::uint64_t value = 0;
            if (!reader.read_u64(value)) {
                return propagate(context, reader);
            }
            break;
        }
        case kDwOpConst1u:
        case kDwOpAddrx:
        case kDwOpConstx:
        case kDwOpConvert:
        case kDwOpReinterpret: {
            if (opcode == kDwOpConst1u) {
                std::uint8_t value = 0;
                if (!reader.read_u8(value)) {
                    return propagate(context, reader);
                }
                instruction.operand = static_cast<std::uint64_t>(value);
            } else {
                if (!reader.read_uleb(instruction.operand)) {
                    return propagate(context, reader);
                }
            }
            break;
        }
        case kDwOpConst1s: {
            std::uint8_t value = 0;
            if (!reader.read_u8(value)) {
                return propagate(context, reader);
            }
            instruction.operand = static_cast<std::uint64_t>(
                sign_extend(static_cast<std::uint64_t>(value), 8U));
            break;
        }
        case kDwOpConst2u: {
            std::uint16_t value = 0;
            if (!reader.read_u16(value)) {
                return propagate(context, reader);
            }
            instruction.operand = static_cast<std::uint64_t>(value);
            break;
        }
        case kDwOpConst2s: {
            std::uint16_t value = 0;
            if (!reader.read_u16(value)) {
                return propagate(context, reader);
            }
            instruction.operand = static_cast<std::uint64_t>(
                sign_extend(static_cast<std::uint64_t>(value), 16U));
            break;
        }
        case kDwOpConst4u: {
            std::uint32_t value = 0;
            if (!reader.read_u32(value)) {
                return propagate(context, reader);
            }
            instruction.operand = static_cast<std::uint64_t>(value);
            break;
        }
        case kDwOpConst4s: {
            std::uint32_t value = 0;
            if (!reader.read_u32(value)) {
                return propagate(context, reader);
            }
            instruction.operand = static_cast<std::uint64_t>(
                sign_extend(static_cast<std::uint64_t>(value), 32U));
            break;
        }
        case kDwOpConst8u:
        case kDwOpConst8s: {
            if (!reader.read_u64(instruction.operand)) {
                return propagate(context, reader);
            }
            break;
        }
        case kDwOpConstu:
            if (!reader.read_uleb(instruction.operand)) {
                return propagate(context, reader);
            }
            break;
        case kDwOpConsts:
            if (!reader.read_sleb(instruction.signed_operand)) {
                return propagate(context, reader);
            }
            instruction.operand =
                static_cast<std::uint64_t>(instruction.signed_operand);
            break;
        case kDwOpPick:
            if (!reader.read_u8(instruction.pick)) {
                return propagate(context, reader);
            }
            break;
        case kDwOpPlusUconst:
        case kDwOpRegx:
        case kDwOpDerefType:
        case kDwOpGnuDerefType:
        case kDwOpGnuConvert:
        case kDwOpGnuReinterpret:
            if (!reader.read_uleb(instruction.operand)) {
                return propagate(context, reader);
            }
            break;
        case kDwOpImplicitPointer:
        case kDwOpGnuImplicitPointer:
            if (!reader.read_uleb(instruction.operand) ||
                !reader.read_sleb(instruction.signed_operand)) {
                return propagate(context, reader);
            }
            break;
        case kDwOpRegvalType:
        case kDwOpGnuRegvalType:
            if (!reader.read_uleb(instruction.operand) ||
                !reader.read_uleb(instruction.operand)) {
                return propagate(context, reader);
            }
            break;
        case kDwOpFbreg:
            if (!reader.read_sleb(instruction.signed_operand)) {
                return propagate(context, reader);
            }
            break;
        case kDwOpBregx:
            if (!reader.read_uleb(instruction.operand) ||
                !reader.read_sleb(instruction.signed_operand)) {
                return propagate(context, reader);
            }
            break;
        case kDwOpBra:
        case kDwOpSkip: {
            std::uint16_t raw = 0;
            if (!reader.read_u16(raw)) {
                return propagate(context, reader);
            }
            const std::int64_t displacement =
                sign_extend(static_cast<std::uint64_t>(raw), 16U);
            const std::int64_t next =
                static_cast<std::int64_t>(reader.position());
            instruction.next = reader.position();
            const std::int64_t target = next + displacement;
            if (target < 0 ||
                static_cast<std::uint64_t>(target) > static_cast<std::uint64_t>(starts.size() - 1U)) {
                return context.fail(ErrorCode::expression_branch_target,
                                    instruction.offset,
                                    "DWARF expression branch target is out of bounds");
            }
            const std::uint64_t absolute_target = static_cast<std::uint64_t>(target);
            if (absolute_target <= instruction.offset) {
                return context.fail(ErrorCode::expression_loop, instruction.offset,
                                    "backward DW_OP_bra/DW_OP_skip can form a loop");
            }
            instruction.branch_target = target;
            break;
        }
        case kDwOpDerefSize:
        case kDwOpXderefSize:
            if (!reader.read_u8(instruction.size)) {
                return propagate(context, reader);
            }
            if (instruction.size != 1U && instruction.size != 2U &&
                instruction.size != 4U && instruction.size != 8U) {
                return context.fail(ErrorCode::unsupported_expression,
                                    instruction.offset,
                                    "DW_OP_deref_size uses an unsupported width");
            }
            break;
        case kDwOpImplicitValue:
        case kDwOpConstType:
        case kDwOpGnuConstType: {
            if (opcode == kDwOpConstType || opcode == kDwOpGnuConstType) {
                std::uint64_t type_offset = 0;
                if (!reader.read_uleb(type_offset)) {
                    return propagate(context, reader);
                }
            }
            std::uint64_t length = 0;
            if (!reader.read_uleb(length)) {
                return propagate(context, reader);
            }
            if (length > reader.remaining()) {
                return context.fail(ErrorCode::invalid_expression, instruction.offset,
                                    "DWARF expression block extends past its bytecode");
            }
            if (!reader.skip(length)) {
                return propagate(context, reader);
            }
            break;
        }
        case kDwOpCall2:
        case kDwOpCall4:
        case kDwOpCallRef:
        case kDwOpEntryValue:
        case kDwOpGnuEntryValue:
        case kDwOpBitPiece:
            return context.fail(ErrorCode::unsupported_expression,
                                instruction.offset,
                                "DWARF operation is not permitted in CFA expressions");
        default:
            break;
    }
    instruction.next = reader.position();
    return true;
}

bool require_stack(Context& context, const std::vector<AbstractValue>& stack,
                   std::size_t count, std::uint64_t offset) {
    if (stack.size() < count) {
        return context.fail(ErrorCode::expression_stack_underflow, offset,
                            "DWARF expression stack underflow");
    }
    return true;
}

bool make_stack_room(Context& context, const std::vector<AbstractValue>& stack,
                     std::size_t count, std::uint64_t offset) {
    if (count > context.limits.max_expression_stack ||
        stack.size() > context.limits.max_expression_stack - count) {
        return context.fail(ErrorCode::expression_stack_overflow, offset,
                            "DWARF expression stack limit exceeded");
    }
    return true;
}

bool push_value(Context& context, std::vector<AbstractValue>& stack,
                const AbstractValue& value, std::uint64_t offset) {
    if (!make_stack_room(context, stack, 1U, offset)) {
        return false;
    }
    stack.push_back(value);
    return true;
}

bool push_unknown(Context& context, std::vector<AbstractValue>& stack,
                  std::uint64_t offset) {
    return push_value(context, stack, AbstractValue{}, offset);
}

bool push_constant(Context& context, std::vector<AbstractValue>& stack,
                   std::uint64_t bits, std::uint64_t offset) {
    AbstractValue value;
    value.constant = true;
    value.bits = bits;
    return push_value(context, stack, value, offset);
}

bool push_stack_address(Context& context, std::vector<AbstractValue>& stack,
                        std::int64_t displacement, std::uint64_t offset) {
    AbstractValue value;
    value.kind = ValueKind::stack;
    value.offset = displacement;
    return push_value(context, stack, value, offset);
}

bool bounded_stack_address(Context& context, const AbstractValue& value,
                           std::uint64_t offset) {
    if (value.kind != ValueKind::stack) {
        return context.fail(ErrorCode::expression_deref_unsafe, offset,
                            "DW_OP_deref* address is not proven to be stack-relative");
    }
    const std::int64_t limit =
        std::max<std::int64_t>(0, context.limits.max_stack_address_offset);
    if (value.offset > limit || value.offset < -limit) {
        return context.fail(ErrorCode::expression_deref_unsafe, offset,
                            "DW_OP_deref* address is outside the bounded stack interval");
    }
    return true;
}

bool add_stack_offset(Context& context, const AbstractValue& base,
                      std::int64_t delta, std::uint64_t offset,
                      AbstractValue& result) {
    if (base.kind != ValueKind::stack) {
        result = AbstractValue{};
        return true;
    }
    std::int64_t adjusted = 0;
    if (!checked_add_i64(base.offset, delta, adjusted)) {
        return context.fail(ErrorCode::arithmetic_overflow, offset,
                            "DWARF stack address arithmetic overflow");
    }
    result = AbstractValue{};
    result.kind = ValueKind::stack;
    result.offset = adjusted;
    return true;
}

bool add_offset_from_constant(Context& context, const AbstractValue& base,
                              std::uint64_t constant, bool subtract,
                              std::uint64_t offset, AbstractValue& result) {
    if (constant > kMaxI64) {
        return context.fail(ErrorCode::arithmetic_overflow, offset,
                            "DWARF stack address constant exceeds signed range");
    }
    std::int64_t delta = static_cast<std::int64_t>(constant);
    if (subtract && !checked_negate_i64(delta, delta)) {
        return context.fail(ErrorCode::arithmetic_overflow, offset,
                            "DWARF stack address subtraction overflow");
    }
    return add_stack_offset(context, base, delta, offset, result);
}

bool validate_expression(Context& context, ByteView expression,
                         std::uint64_t section_offset, std::size_t& instruction_count) {
    instruction_count = 0;
    if (expression.size == 0U) {
        return context.fail(ErrorCode::invalid_expression, section_offset,
                            "empty DWARF expression");
    }
    if (expression.size > context.limits.max_expression_bytes) {
        return context.fail(ErrorCode::resource_limit, section_offset,
                            "DWARF expression byte limit exceeded");
    }
    Reader reader(expression.data, static_cast<std::uint64_t>(expression.size), 0U,
                  static_cast<std::uint64_t>(expression.size));
    std::vector<std::uint8_t> starts(expression.size + 1U, 0U);
    std::vector<ExprInstruction> instructions;
    instructions.reserve(std::min(expression.size, context.limits.max_expression_instructions));
    while (!reader.at_end()) {
        if (instruction_count >= context.limits.max_expression_instructions) {
            return context.fail(ErrorCode::expression_instruction_limit,
                                section_offset + reader.position(),
                                "DWARF expression instruction limit exceeded");
        }
        if (context.report.expression_instruction_count >=
            static_cast<std::uint64_t>(context.limits.max_total_expression_instructions)) {
            return context.fail(ErrorCode::resource_limit,
                                section_offset + reader.position(),
                                "total DWARF expression instruction budget exceeded");
        }
        ExprInstruction instruction;
        if (!parse_expression_instruction(context, reader, instruction, starts)) {
            return false;
        }
        starts[static_cast<std::size_t>(instruction.offset)] = 1U;
        instructions.push_back(instruction);
        ++instruction_count;
        ++context.report.expression_instruction_count;
    }
    starts[expression.size] = 1U;

    for (const ExprInstruction& instruction : instructions) {
        if (instruction.branch_target < 0) {
            continue;
        }
        const std::uint64_t target =
            static_cast<std::uint64_t>(instruction.branch_target);
        if (target != static_cast<std::uint64_t>(expression.size) &&
            starts[static_cast<std::size_t>(target)] == 0U) {
            return context.fail(ErrorCode::expression_branch_target,
                                section_offset + instruction.offset,
                                "branch target is not an instruction boundary");
        }
    }

    std::vector<std::size_t> instruction_at(expression.size + 1U,
                                            std::numeric_limits<std::size_t>::max());
    for (std::size_t index = 0; index < instructions.size(); ++index) {
        instruction_at[static_cast<std::size_t>(instructions[index].offset)] = index;
    }

    struct Frame {
        std::uint64_t pc;
        std::vector<AbstractValue> stack;
    };
    std::map<std::uint64_t, std::vector<AbstractValue>> states;
    std::vector<Frame> work;
    states.emplace(0U, std::vector<AbstractValue>{});
    work.push_back(Frame{0U, std::vector<AbstractValue>{}});
    bool reached_end = false;
    std::vector<AbstractValue> end_stack;
    std::size_t processed = 0;
    const std::size_t instruction_limit =
        context.limits.max_expression_instructions;
    const std::size_t max_steps =
        instruction_limit > std::numeric_limits<std::size_t>::max() / 8U
            ? std::numeric_limits<std::size_t>::max()
            : std::max<std::size_t>(64U, instruction_limit * 8U);

    while (!work.empty()) {
        if (++processed > max_steps) {
            return context.fail(ErrorCode::resource_limit, section_offset,
                                "DWARF expression control-flow state limit exceeded");
        }
        Frame frame = std::move(work.back());
        work.pop_back();
        std::uint64_t pc = frame.pc;
        std::vector<AbstractValue> stack = std::move(frame.stack);
        if (pc == static_cast<std::uint64_t>(expression.size)) {
            if (!reached_end) {
                reached_end = true;
                end_stack = stack;
            } else if (!merge_stacks(end_stack, stack, end_stack)) {
                return context.fail(ErrorCode::invalid_expression, section_offset,
                                    "inconsistent DWARF expression stack depth at end");
            }
            continue;
        }
        const std::size_t index = instruction_at[static_cast<std::size_t>(pc)];
        if (index == std::numeric_limits<std::size_t>::max()) {
            return context.fail(ErrorCode::expression_branch_target,
                                section_offset + pc,
                                "DWARF expression control transfer is not aligned");
        }
        const ExprInstruction& instruction = instructions[index];
        std::vector<std::uint64_t> successors;
        bool branch_taken = false;

        auto schedule = [&](std::uint64_t target) {
            successors.push_back(target);
        };

        const auto pop_one = [&]() {
            AbstractValue value = stack.back();
            stack.pop_back();
            return value;
        };

        switch (instruction.opcode) {
            case kDwOpAddr:
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpDeref:
            case kDwOpDerefSize: {
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                const AbstractValue address = pop_one();
                if (!bounded_stack_address(context, address, instruction.offset)) {
                    return false;
                }
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpXderef:
            case kDwOpXderefSize: {
                if (!require_stack(context, stack, 2U, instruction.offset)) {
                    return false;
                }
                const AbstractValue address = pop_one();
                (void)pop_one();
                if (!bounded_stack_address(context, address, instruction.offset)) {
                    return false;
                }
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpConst1u:
            case kDwOpConst2u:
            case kDwOpConst4u:
            case kDwOpConst8u:
            case kDwOpConstu:
                if (!push_constant(context, stack, instruction.operand,
                                   instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpConst1s:
            case kDwOpConst2s:
            case kDwOpConst4s:
            case kDwOpConst8s:
            case kDwOpConsts:
                if (!push_constant(context, stack, instruction.operand,
                                   instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpDup:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                {
                    const AbstractValue value = stack.back();
                    if (!push_value(context, stack, value, instruction.offset)) {
                        return false;
                    }
                }
                break;
            case kDwOpDrop:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                (void)pop_one();
                break;
            case kDwOpOver:
                if (!require_stack(context, stack, 2U, instruction.offset)) {
                    return false;
                }
                {
                    const AbstractValue value = stack[stack.size() - 2U];
                    if (!push_value(context, stack, value, instruction.offset)) {
                        return false;
                    }
                }
                break;
            case kDwOpPick: {
                const std::size_t pick = static_cast<std::size_t>(instruction.pick);
                if (pick == std::numeric_limits<std::size_t>::max() ||
                    pick + 1U > stack.size()) {
                    return context.fail(ErrorCode::expression_stack_underflow,
                                        instruction.offset,
                                        "DW_OP_pick index exceeds stack depth");
                }
                const AbstractValue value = stack[stack.size() - 1U - pick];
                if (!push_value(context, stack, value, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpSwap:
                if (!require_stack(context, stack, 2U, instruction.offset)) {
                    return false;
                }
                std::swap(stack[stack.size() - 1U], stack[stack.size() - 2U]);
                break;
            case kDwOpRot:
                if (!require_stack(context, stack, 3U, instruction.offset)) {
                    return false;
                }
                std::swap(stack[stack.size() - 1U], stack[stack.size() - 2U]);
                std::swap(stack[stack.size() - 2U], stack[stack.size() - 3U]);
                break;
            case kDwOpAbs:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                if (stack.back().constant) {
                    const std::int64_t value = bits_to_signed(stack.back().bits);
                    if (value == std::numeric_limits<std::int64_t>::min()) {
                        return context.fail(ErrorCode::arithmetic_overflow,
                                            instruction.offset,
                                            "DW_OP_abs overflow");
                    }
                    stack.back().bits = static_cast<std::uint64_t>(
                        value < 0 ? -value : value);
                } else {
                    stack.back() = AbstractValue{};
                }
                break;
            case kDwOpNeg:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                if (stack.back().constant) {
                    std::int64_t value = 0;
                    if (!checked_negate_i64(bits_to_signed(stack.back().bits), value)) {
                        return context.fail(ErrorCode::arithmetic_overflow,
                                            instruction.offset,
                                            "DW_OP_neg overflow");
                    }
                    stack.back().bits = static_cast<std::uint64_t>(value);
                } else {
                    stack.back() = AbstractValue{};
                }
                break;
            case kDwOpNot:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                if (stack.back().constant) {
                    stack.back().bits = ~stack.back().bits;
                } else {
                    stack.back() = AbstractValue{};
                }
                break;
            case kDwOpPlusUconst: {
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                AbstractValue& top = stack.back();
                if (top.kind == ValueKind::stack) {
                    if (!add_offset_from_constant(context, top, instruction.operand,
                                                  false, instruction.offset, top)) {
                        return false;
                    }
                } else if (top.constant) {
                    if (instruction.operand > kMaxU64 - top.bits) {
                        return context.fail(ErrorCode::arithmetic_overflow,
                                            instruction.offset,
                                            "DW_OP_plus_uconst overflow");
                    }
                    top.bits += instruction.operand;
                } else {
                    top = AbstractValue{};
                }
                break;
            }
            case kDwOpPlus:
            case kDwOpMinus:
            case kDwOpMul: {
                if (!require_stack(context, stack, 2U, instruction.offset)) {
                    return false;
                }
                const AbstractValue right = pop_one();
                const AbstractValue left = pop_one();
                AbstractValue result;
                if (instruction.opcode == kDwOpPlus) {
                    if (left.kind == ValueKind::stack && right.constant) {
                        if (!add_offset_from_constant(context, left, right.bits, false,
                                                      instruction.offset, result)) {
                            return false;
                        }
                    } else if (right.kind == ValueKind::stack && left.constant) {
                        if (!add_offset_from_constant(context, right, left.bits, false,
                                                      instruction.offset, result)) {
                            return false;
                        }
                    } else if (left.constant && right.constant) {
                        result.constant = true;
                        result.bits = left.bits + right.bits;
                        if (result.bits < left.bits) {
                            return context.fail(ErrorCode::arithmetic_overflow,
                                                instruction.offset,
                                                "DW_OP_plus overflow");
                        }
                    }
                } else if (instruction.opcode == kDwOpMinus) {
                    if (left.kind == ValueKind::stack && right.constant) {
                        if (!add_offset_from_constant(context, left, right.bits, true,
                                                      instruction.offset, result)) {
                            return false;
                        }
                    } else if (left.constant && right.constant) {
                        result.constant = true;
                        result.bits = left.bits - right.bits;
                    }
                } else {
                    if (left.constant && right.constant) {
                        std::int64_t product = 0;
                        if (!checked_mul_i64(bits_to_signed(left.bits),
                                             bits_to_signed(right.bits), product)) {
                            return context.fail(ErrorCode::arithmetic_overflow,
                                                instruction.offset,
                                                "DW_OP_mul overflow");
                        }
                        result.constant = true;
                        result.bits = static_cast<std::uint64_t>(product);
                    }
                }
                if (!push_value(context, stack, result, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpAnd:
            case kDwOpOr:
            case kDwOpXor:
            case kDwOpShl:
            case kDwOpShr:
            case kDwOpShra:
            case kDwOpDiv:
            case kDwOpMod: {
                if (!require_stack(context, stack, 2U, instruction.offset)) {
                    return false;
                }
                const AbstractValue right = pop_one();
                const AbstractValue left = pop_one();
                AbstractValue result;
                if (left.constant && right.constant) {
                    result.constant = true;
                    switch (instruction.opcode) {
                        case kDwOpAnd:
                            result.bits = left.bits & right.bits;
                            break;
                        case kDwOpOr:
                            result.bits = left.bits | right.bits;
                            break;
                        case kDwOpXor:
                            result.bits = left.bits ^ right.bits;
                            break;
                        case kDwOpShl:
                            result.bits = right.bits >= 64U
                                              ? 0U
                                              : left.bits << right.bits;
                            break;
                        case kDwOpShr:
                            result.bits = right.bits >= 64U
                                              ? 0U
                                              : left.bits >> right.bits;
                            break;
                        case kDwOpShra:
                            result.bits = right.bits >= 64U
                                              ? static_cast<std::uint64_t>(
                                                    bits_to_signed(left.bits) < 0 ? -1 : 0)
                                              : static_cast<std::uint64_t>(
                                                    bits_to_signed(left.bits) >>
                                                    static_cast<unsigned>(right.bits));
                            break;
                        case kDwOpDiv:
                            if (right.bits == 0U) {
                                result.constant = false;
                            } else {
                                result.bits = left.bits / right.bits;
                            }
                            break;
                        case kDwOpMod:
                            if (right.bits == 0U) {
                                result.constant = false;
                            } else {
                                result.bits = left.bits % right.bits;
                            }
                            break;
                        default:
                            break;
                    }
                }
                if (!push_value(context, stack, result, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpBra: {
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                (void)pop_one();
                branch_taken = true;
                schedule(static_cast<std::uint64_t>(instruction.branch_target));
                schedule(instruction.next);
                break;
            }
            case kDwOpSkip:
                branch_taken = true;
                schedule(static_cast<std::uint64_t>(instruction.branch_target));
                break;
            case kDwOpEq:
            case kDwOpGe:
            case kDwOpGt:
            case kDwOpLe:
            case kDwOpLt:
            case kDwOpNe: {
                if (!require_stack(context, stack, 2U, instruction.offset)) {
                    return false;
                }
                const AbstractValue right = pop_one();
                const AbstractValue left = pop_one();
                AbstractValue result;
                if (left.constant && right.constant) {
                    bool truth = false;
                    switch (instruction.opcode) {
                        case kDwOpEq:
                            truth = left.bits == right.bits;
                            break;
                        case kDwOpGe:
                            truth = bits_to_signed(left.bits) >=
                                    bits_to_signed(right.bits);
                            break;
                        case kDwOpGt:
                            truth = bits_to_signed(left.bits) >
                                    bits_to_signed(right.bits);
                            break;
                        case kDwOpLe:
                            truth = bits_to_signed(left.bits) <=
                                    bits_to_signed(right.bits);
                            break;
                        case kDwOpLt:
                            truth = bits_to_signed(left.bits) <
                                    bits_to_signed(right.bits);
                            break;
                        case kDwOpNe:
                            truth = left.bits != right.bits;
                            break;
                        default:
                            break;
                    }
                    result.constant = true;
                    result.bits = truth ? 1U : 0U;
                }
                if (!push_value(context, stack, result, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpLit0:
            case kDwOpLit0 + 1:
            case kDwOpLit0 + 2:
            case kDwOpLit0 + 3:
            case kDwOpLit0 + 4:
            case kDwOpLit0 + 5:
            case kDwOpLit0 + 6:
            case kDwOpLit0 + 7:
            case kDwOpLit0 + 8:
            case kDwOpLit0 + 9:
            case kDwOpLit0 + 10:
            case kDwOpLit0 + 11:
            case kDwOpLit0 + 12:
            case kDwOpLit0 + 13:
            case kDwOpLit0 + 14:
            case kDwOpLit0 + 15:
            case kDwOpLit0 + 16:
            case kDwOpLit0 + 17:
            case kDwOpLit0 + 18:
            case kDwOpLit0 + 19:
            case kDwOpLit0 + 20:
            case kDwOpLit0 + 21:
            case kDwOpLit0 + 22:
            case kDwOpLit0 + 23:
            case kDwOpLit0 + 24:
            case kDwOpLit0 + 25:
            case kDwOpLit0 + 26:
            case kDwOpLit0 + 27:
            case kDwOpLit0 + 28:
            case kDwOpLit0 + 29:
            case kDwOpLit0 + 30:
            case kDwOpLit31: {
                const std::uint8_t literal = static_cast<std::uint8_t>(
                    instruction.opcode - kDwOpLit0);
                if (!push_constant(context, stack, static_cast<std::uint64_t>(literal),
                                   instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpReg0:
            case kDwOpReg0 + 1:
            case kDwOpReg0 + 2:
            case kDwOpReg0 + 3:
            case kDwOpReg0 + 4:
            case kDwOpReg0 + 5:
            case kDwOpReg0 + 6:
            case kDwOpReg0 + 7:
            case kDwOpReg0 + 8:
            case kDwOpReg0 + 9:
            case kDwOpReg0 + 10:
            case kDwOpReg0 + 11:
            case kDwOpReg0 + 12:
            case kDwOpReg0 + 13:
            case kDwOpReg0 + 14:
            case kDwOpReg0 + 15:
            case kDwOpReg0 + 16:
            case kDwOpReg0 + 17:
            case kDwOpReg0 + 18:
            case kDwOpReg0 + 19:
            case kDwOpReg0 + 20:
            case kDwOpReg0 + 21:
            case kDwOpReg0 + 22:
            case kDwOpReg0 + 23:
            case kDwOpReg0 + 24:
            case kDwOpReg0 + 25:
            case kDwOpReg0 + 26:
            case kDwOpReg0 + 27:
            case kDwOpReg0 + 28:
            case kDwOpReg0 + 29:
            case kDwOpReg0 + 30:
            case kDwOpReg31: {
                const std::uint8_t reg = static_cast<std::uint8_t>(
                    instruction.opcode - kDwOpReg0);
                if (!register_in_range(context, static_cast<std::uint64_t>(reg),
                                       instruction.offset, false)) {
                    return false;
                }
                if (reg == 6U || reg == 7U) {
                    if (!push_stack_address(context, stack, 0, instruction.offset)) {
                        return false;
                    }
                } else if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpBreg0:
            case kDwOpBreg0 + 1:
            case kDwOpBreg0 + 2:
            case kDwOpBreg0 + 3:
            case kDwOpBreg0 + 4:
            case kDwOpBreg0 + 5:
            case kDwOpBreg0 + 6:
            case kDwOpBreg0 + 7:
            case kDwOpBreg0 + 8:
            case kDwOpBreg0 + 9:
            case kDwOpBreg0 + 10:
            case kDwOpBreg0 + 11:
            case kDwOpBreg0 + 12:
            case kDwOpBreg0 + 13:
            case kDwOpBreg0 + 14:
            case kDwOpBreg0 + 15:
            case kDwOpBreg0 + 16:
            case kDwOpBreg0 + 17:
            case kDwOpBreg0 + 18:
            case kDwOpBreg0 + 19:
            case kDwOpBreg0 + 20:
            case kDwOpBreg0 + 21:
            case kDwOpBreg0 + 22:
            case kDwOpBreg0 + 23:
            case kDwOpBreg0 + 24:
            case kDwOpBreg0 + 25:
            case kDwOpBreg0 + 26:
            case kDwOpBreg0 + 27:
            case kDwOpBreg0 + 28:
            case kDwOpBreg0 + 29:
            case kDwOpBreg0 + 30:
            case kDwOpBreg31: {
                const std::uint8_t reg = static_cast<std::uint8_t>(
                    instruction.opcode - kDwOpBreg0);
                if (!register_in_range(context, static_cast<std::uint64_t>(reg),
                                       instruction.offset, false)) {
                    return false;
                }
                if (reg == 6U || reg == 7U) {
                    if (!push_stack_address(context, stack,
                                            instruction.signed_operand,
                                            instruction.offset)) {
                        return false;
                    }
                } else if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpRegx:
                if (!register_in_range(context, instruction.operand,
                                       instruction.offset, false)) {
                    return false;
                }
                if (instruction.operand == 6U || instruction.operand == 7U) {
                    if (!push_stack_address(context, stack, 0, instruction.offset)) {
                        return false;
                    }
                } else if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpFbreg:
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpBregx:
                if (!register_in_range(context, instruction.operand,
                                       instruction.offset, false)) {
                    return false;
                }
                if (instruction.operand == 6U || instruction.operand == 7U) {
                    if (!push_stack_address(context, stack,
                                            instruction.signed_operand,
                                            instruction.offset)) {
                        return false;
                    }
                } else if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpPiece:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                (void)pop_one();
                break;
            case kDwOpNop:
                break;
            case kDwOpPushObjectAddress:
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpFormTlsAddress:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                (void)pop_one();
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpCallFrameCfa:
                if (!push_stack_address(context, stack, 0, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpImplicitValue:
            case kDwOpAddrx:
            case kDwOpConstx:
            case kDwOpConstType:
            case kDwOpGnuConstType:
            case kDwOpRegvalType:
            case kDwOpGnuRegvalType:
            case kDwOpGnuUninit:
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpConvert:
            case kDwOpReinterpret:
            case kDwOpGnuConvert:
            case kDwOpGnuReinterpret:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                (void)pop_one();
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpStackValue:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpImplicitPointer:
            case kDwOpGnuImplicitPointer:
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpDerefType:
            case kDwOpGnuDerefType: {
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                const AbstractValue address = pop_one();
                if (!bounded_stack_address(context, address, instruction.offset)) {
                    return false;
                }
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            }
            case kDwOpGnuPushTlsAddress:
                if (!require_stack(context, stack, 1U, instruction.offset)) {
                    return false;
                }
                (void)pop_one();
                if (!push_unknown(context, stack, instruction.offset)) {
                    return false;
                }
                break;
            case kDwOpCall2:
            case kDwOpCall4:
            case kDwOpCallRef:
            case kDwOpBitPiece:
            case kDwOpEntryValue:
            case kDwOpGnuEntryValue:
                return context.fail(ErrorCode::unsupported_expression,
                                    instruction.offset,
                                    "DWARF operation is unsafe in unwind expressions");
            default:
                return context.fail(ErrorCode::unsupported_expression,
                                    instruction.offset,
                                    "unsupported DWARF expression opcode " +
                                        std::to_string(instruction.opcode));
        }

        if (!branch_taken) {
            schedule(instruction.next);
        }
        for (const std::uint64_t successor : successors) {
            auto found = states.find(successor);
            if (found == states.end()) {
                states.emplace(successor, stack);
                work.push_back(Frame{successor, stack});
                continue;
            }
            std::vector<AbstractValue> merged;
            if (!merge_stacks(found->second, stack, merged)) {
                return context.fail(ErrorCode::invalid_expression,
                                    section_offset + successor,
                                    "inconsistent stack depth at control-flow join");
            }
            if (!std::equal(merged.begin(), merged.end(), found->second.begin(),
                            same_value)) {
                found->second = merged;
                work.push_back(Frame{successor, std::move(merged)});
            }
        }
    }

    if (!reached_end) {
        return context.fail(ErrorCode::invalid_expression, section_offset,
                            "DWARF expression has no reachable end");
    }
    if (end_stack.empty()) {
        return context.fail(ErrorCode::expression_stack_underflow, section_offset,
                            "DWARF expression does not produce a value");
    }
    return true;
}

bool validate_expression_block(Context& context, Reader& reader,
                               std::uint64_t section_base,
                               std::size_t& expression_instructions) {
    std::uint64_t length = 0;
    if (!reader.read_uleb(length)) {
        return propagate(context, reader);
    }
    if (length == 0U) {
        return context.fail(ErrorCode::invalid_expression, reader.position(),
                            "empty DWARF expression block");
    }
    if (length > reader.remaining()) {
        return context.fail(ErrorCode::invalid_expression, reader.position(),
                            "DWARF expression block extends past record");
    }
    if (length > static_cast<std::uint64_t>(context.limits.max_expression_bytes)) {
        return context.fail(ErrorCode::resource_limit, reader.position(),
                            "DWARF expression byte limit exceeded");
    }
    const std::uint64_t start = reader.position();
    const ByteView expression(reader.data() + static_cast<std::size_t>(start),
                              static_cast<std::size_t>(length));
    if (!validate_expression(context, expression, section_base + start,
                             expression_instructions)) {
        return false;
    }
    return reader.seek(start + length);
}

bool advance_location(Context& context, std::uint64_t code_alignment,
                      std::uint64_t delta, std::uint64_t offset,
                      std::uint64_t& location) {
    std::uint64_t scaled = 0;
    if (code_alignment == 0U ||
        !checked_mul_u64(delta, code_alignment, scaled) ||
        !checked_add_u64(location, scaled, location)) {
        return context.fail(ErrorCode::arithmetic_overflow, offset,
                            "CFA location advance overflow");
    }
    return true;
}

bool validate_cfa_instructions(Context& context, Reader& reader,
                               std::uint8_t address_size,
                               std::uint64_t code_alignment,
                               std::int64_t data_alignment,
                               std::size_t& instruction_count,
                               std::size_t& expression_instructions) {
    instruction_count = 0;
    expression_instructions = 0;
    std::uint64_t location = 0;
    std::size_t state_depth = 0;
    while (!reader.at_end()) {
        const std::uint64_t instruction_offset = reader.position();
        if (!add_instructions(context, 1U, instruction_offset)) {
            return false;
        }
        std::uint8_t opcode = 0;
        if (!reader.read_u8(opcode)) {
            return propagate(context, reader);
        }
        ++instruction_count;
        const std::uint8_t primary = static_cast<std::uint8_t>(opcode & 0xc0U);
        const std::uint8_t operand = static_cast<std::uint8_t>(opcode & 0x3fU);

        if (primary == kDwCfaAdvanceLoc) {
            if (!advance_location(context, code_alignment,
                                  static_cast<std::uint64_t>(operand),
                                  instruction_offset, location)) {
                return false;
            }
            continue;
        }
        if (primary == kDwCfaOffset) {
            if (!register_in_range(context, static_cast<std::uint64_t>(operand),
                                   instruction_offset, false)) {
                return false;
            }
            std::uint64_t offset_value = 0;
            if (!reader.read_uleb(offset_value)) {
                return propagate(context, reader);
            }
            std::int64_t ignored = 0;
            if (!multiply_uleb_by_signed(offset_value, data_alignment, ignored)) {
                return context.fail(ErrorCode::arithmetic_overflow,
                                    instruction_offset,
                                    "CFA offset multiplication overflow");
            }
            continue;
        }
        if (primary == kDwCfaRestore) {
            if (!register_in_range(context, static_cast<std::uint64_t>(operand),
                                   instruction_offset, false)) {
                return false;
            }
            continue;
        }

        switch (opcode) {
            case 0x00:
                break;
            case 0x01: {
                std::uint64_t value = 0;
                if (address_size == 8U) {
                    if (!reader.read_u64(value)) {
                        return propagate(context, reader);
                    }
                } else if (address_size == 4U) {
                    std::uint32_t short_value = 0;
                    if (!reader.read_u32(short_value)) {
                        return propagate(context, reader);
                    }
                    value = static_cast<std::uint64_t>(short_value);
                } else {
                    return context.fail(ErrorCode::unsupported_address_size,
                                        instruction_offset,
                                        "unsupported CFA address size");
                }
                location = value;
                break;
            }
            case 0x02: {
                std::uint8_t value = 0;
                if (!reader.read_u8(value)) {
                    return propagate(context, reader);
                }
                if (!advance_location(context, code_alignment,
                                      static_cast<std::uint64_t>(value),
                                      instruction_offset, location)) {
                    return false;
                }
                break;
            }
            case 0x03: {
                std::uint16_t value = 0;
                if (!reader.read_u16(value)) {
                    return propagate(context, reader);
                }
                if (!advance_location(context, code_alignment,
                                      static_cast<std::uint64_t>(value),
                                      instruction_offset, location)) {
                    return false;
                }
                break;
            }
            case 0x04: {
                std::uint32_t value = 0;
                if (!reader.read_u32(value)) {
                    return propagate(context, reader);
                }
                if (!advance_location(context, code_alignment,
                                      static_cast<std::uint64_t>(value),
                                      instruction_offset, location)) {
                    return false;
                }
                break;
            }
            case 0x05:
            case 0x11: {
                std::uint64_t reg = 0;
                if (!reader.read_uleb(reg)) {
                    return propagate(context, reader);
                }
                if (!register_in_range(context, reg, instruction_offset, false)) {
                    return false;
                }
                std::int64_t offset_value = 0;
                if (opcode == 0x05) {
                    std::uint64_t unsigned_offset = 0;
                    if (!reader.read_uleb(unsigned_offset)) {
                        return propagate(context, reader);
                    }
                    if (!multiply_uleb_by_signed(unsigned_offset, data_alignment,
                                                 offset_value)) {
                        return context.fail(ErrorCode::arithmetic_overflow,
                                            instruction_offset,
                                            "CFA offset multiplication overflow");
                    }
                } else {
                    std::int64_t signed_offset = 0;
                    if (!reader.read_sleb(signed_offset)) {
                        return propagate(context, reader);
                    }
                    if (!checked_mul_i64(signed_offset, data_alignment,
                                         offset_value)) {
                        return context.fail(ErrorCode::arithmetic_overflow,
                                            instruction_offset,
                                            "signed CFA offset multiplication overflow");
                    }
                }
                break;
            }
            case 0x06:
            case 0x07:
            case 0x08:
            case 0x0d: {
                std::uint64_t reg = 0;
                if (!reader.read_uleb(reg)) {
                    return propagate(context, reader);
                }
                const bool cfa_base = opcode == 0x0d;
                if (!register_in_range(context, reg, instruction_offset, cfa_base)) {
                    return false;
                }
                break;
            }
            case 0x09: {
                std::uint64_t reg1 = 0;
                std::uint64_t reg2 = 0;
                if (!reader.read_uleb(reg1) || !reader.read_uleb(reg2)) {
                    return propagate(context, reader);
                }
                if (!register_in_range(context, reg1, instruction_offset, false) ||
                    !register_in_range(context, reg2, instruction_offset, false)) {
                    return false;
                }
                break;
            }
            case 0x0a:
                if (state_depth >= context.limits.max_state_depth) {
                    return context.fail(ErrorCode::state_stack_overflow,
                                        instruction_offset,
                                        "CFA remember_state stack limit exceeded");
                }
                ++state_depth;
                break;
            case 0x0b:
                if (state_depth == 0U) {
                    return context.fail(ErrorCode::state_stack_underflow,
                                        instruction_offset,
                                        "CFA restore_state stack underflow");
                }
                --state_depth;
                break;
            case 0x0c: {
                std::uint64_t reg = 0;
                std::uint64_t unsigned_offset = 0;
                if (!reader.read_uleb(reg) || !reader.read_uleb(unsigned_offset)) {
                    return propagate(context, reader);
                }
                if (!register_in_range(context, reg, instruction_offset, true)) {
                    return false;
                }
                if (unsigned_offset > kMaxI64) {
                    return context.fail(ErrorCode::arithmetic_overflow,
                                        instruction_offset,
                                        "CFA offset exceeds signed 64-bit range");
                }
                break;
            }
            case 0x0e: {
                std::uint64_t unsigned_offset = 0;
                if (!reader.read_uleb(unsigned_offset)) {
                    return propagate(context, reader);
                }
                if (unsigned_offset > kMaxI64) {
                    return context.fail(ErrorCode::arithmetic_overflow,
                                        instruction_offset,
                                        "CFA offset exceeds signed 64-bit range");
                }
                break;
            }
            case 0x0f: {
                std::size_t count = 0;
                if (!validate_expression_block(context, reader, 0U, count)) {
                    return false;
                }
                expression_instructions += count;
                break;
            }
            case 0x10:
            case 0x16: {
                std::uint64_t reg = 0;
                if (!reader.read_uleb(reg)) {
                    return propagate(context, reader);
                }
                if (!register_in_range(context, reg, instruction_offset, false)) {
                    return false;
                }
                std::size_t count = 0;
                if (!validate_expression_block(context, reader, 0U, count)) {
                    return false;
                }
                expression_instructions += count;
                break;
            }
            case 0x12: {
                std::uint64_t reg = 0;
                std::int64_t signed_offset = 0;
                if (!reader.read_uleb(reg) || !reader.read_sleb(signed_offset)) {
                    return propagate(context, reader);
                }
                if (!register_in_range(context, reg, instruction_offset, true)) {
                    return false;
                }
                std::int64_t ignored = 0;
                if (!checked_mul_i64(signed_offset, data_alignment, ignored)) {
                    return context.fail(ErrorCode::arithmetic_overflow,
                                        instruction_offset,
                                        "signed CFA offset multiplication overflow");
                }
                break;
            }
            case 0x13: {
                std::int64_t signed_offset = 0;
                if (!reader.read_sleb(signed_offset)) {
                    return propagate(context, reader);
                }
                std::int64_t ignored = 0;
                if (!checked_mul_i64(signed_offset, data_alignment, ignored)) {
                    return context.fail(ErrorCode::arithmetic_overflow,
                                        instruction_offset,
                                        "signed CFA offset multiplication overflow");
                }
                break;
            }
            case 0x14:
            case 0x2f: {
                std::uint64_t reg = 0;
                std::uint64_t unsigned_offset = 0;
                if (!reader.read_uleb(reg) || !reader.read_uleb(unsigned_offset)) {
                    return propagate(context, reader);
                }
                if (!register_in_range(context, reg, instruction_offset, false)) {
                    return false;
                }
                std::int64_t offset_value = 0;
                if (!multiply_uleb_by_signed(unsigned_offset, data_alignment,
                                             offset_value)) {
                    return context.fail(ErrorCode::arithmetic_overflow,
                                        instruction_offset,
                                        "CFA offset multiplication overflow");
                }
                if (opcode == 0x2f) {
                    std::int64_t ignored = 0;
                    if (!checked_negate_i64(offset_value, ignored)) {
                        return context.fail(ErrorCode::arithmetic_overflow,
                                            instruction_offset,
                                            "CFA negative offset overflow");
                    }
                }
                break;
            }
            case 0x15: {
                std::uint64_t reg = 0;
                std::int64_t signed_offset = 0;
                if (!reader.read_uleb(reg) || !reader.read_sleb(signed_offset)) {
                    return propagate(context, reader);
                }
                if (!register_in_range(context, reg, instruction_offset, false)) {
                    return false;
                }
                std::int64_t ignored = 0;
                if (!checked_mul_i64(signed_offset, data_alignment, ignored)) {
                    return context.fail(ErrorCode::arithmetic_overflow,
                                        instruction_offset,
                                        "signed CFA offset multiplication overflow");
                }
                break;
            }
            case 0x2e: {
                std::uint64_t size = 0;
                if (!reader.read_uleb(size)) {
                    return propagate(context, reader);
                }
                if (size > kMaxI64) {
                    return context.fail(ErrorCode::arithmetic_overflow,
                                        instruction_offset,
                                        "GNU args size exceeds signed range");
                }
                break;
            }
            default:
                return context.fail(ErrorCode::invalid_cfa_instruction,
                                    instruction_offset,
                                    "unsupported CFA opcode " +
                                        std::to_string(opcode));
        }
    }
    if (state_depth != 0U) {
        return context.fail(ErrorCode::state_stack_unbalanced, reader.limit(),
                            "CFA remember_state stack is not balanced");
    }
    return true;
}

bool parse_cie(Context& context, Reader& reader, std::uint64_t record_offset,
               std::uint64_t body_length, CieRecord& cie) {
    std::uint32_t cie_id = 0;
    if (!reader.read_u32(cie_id)) {
        return propagate(context, reader);
    }
    if (cie_id != 0U) {
        return context.fail(ErrorCode::invalid_cie_id, record_offset,
                            "CIE id is not zero");
    }
    std::uint8_t version = 0;
    if (!reader.read_u8(version)) {
        return propagate(context, reader);
    }
    if (version != 1U && version != 3U) {
        return context.fail(ErrorCode::unsupported_version, reader.position() - 1U,
                            "only CIE versions 1 and 3 are supported");
    }
    std::string augmentation;
    bool terminated = false;
    while (!reader.at_end()) {
        if (augmentation.size() >= context.limits.max_augmentation_bytes) {
            return context.fail(ErrorCode::resource_limit, reader.position(),
                                "CIE augmentation string limit exceeded");
        }
        std::uint8_t byte = 0;
        if (!reader.read_u8(byte)) {
            return propagate(context, reader);
        }
        if (byte == 0U) {
            terminated = true;
            break;
        }
        augmentation.push_back(static_cast<char>(byte));
    }
    if (!terminated) {
        return context.fail(ErrorCode::invalid_augmentation, reader.position(),
                            "unterminated CIE augmentation string");
    }
    if (!augmentation.empty() && augmentation.front() != 'z') {
        return context.fail(ErrorCode::unsupported_augmentation, record_offset,
                            "unsupported non-z CIE augmentation");
    }
    const std::uint8_t address_size = 8U;
    std::uint64_t code_alignment = 0;
    if (!reader.read_uleb(code_alignment)) {
        return propagate(context, reader);
    }
    if (code_alignment == 0U) {
        return context.fail(ErrorCode::invalid_augmentation, reader.position(),
                            "code alignment factor must be non-zero");
    }
    std::int64_t data_alignment = 0;
    if (!reader.read_sleb(data_alignment)) {
        return propagate(context, reader);
    }
    std::uint64_t return_register_value = 0;
    if (version == 1U) {
        std::uint8_t short_register = 0;
        if (!reader.read_u8(short_register)) {
            return propagate(context, reader);
        }
        return_register_value = static_cast<std::uint64_t>(short_register);
    } else if (!reader.read_uleb(return_register_value)) {
        return propagate(context, reader);
    }
    if (!register_in_range(context, return_register_value,
                           reader.position(), false)) {
        return false;
    }
    const std::uint8_t return_register =
        static_cast<std::uint8_t>(return_register_value);

    std::uint8_t fde_encoding = kDwEhPeAbsptr;
    std::uint8_t lsda_encoding = kDwEhPeOmit;
    std::uint8_t personality_encoding = kDwEhPeOmit;
    bool signal_frame = false;
    bool has_z = !augmentation.empty() && augmentation.front() == 'z';
    if (has_z) {
        std::uint64_t augmentation_length = 0;
        if (!reader.read_uleb(augmentation_length)) {
            return propagate(context, reader);
        }
        if (augmentation_length > static_cast<std::uint64_t>(
                                      context.limits.max_augmentation_bytes)) {
            return context.fail(ErrorCode::resource_limit, reader.position(),
                                "CIE augmentation data limit exceeded");
        }
        if (augmentation_length > reader.remaining()) {
            return context.fail(ErrorCode::invalid_augmentation_length,
                                reader.position(),
                                "CIE augmentation data extends past record");
        }
        const std::uint64_t augmentation_end = reader.position() + augmentation_length;
        Reader augmentation_reader(reader.data(), reader.size(), reader.position(),
                                   augmentation_end);
        for (std::size_t index = 1U; index < augmentation.size(); ++index) {
            const char kind = augmentation[index];
            if (kind == 'L') {
                if (!augmentation_reader.read_u8(lsda_encoding)) {
                    return propagate(context, augmentation_reader);
                }
                if (!valid_pointer_encoding(context, lsda_encoding,
                                            augmentation_reader.position() - 1U, true)) {
                    return false;
                }
            } else if (kind == 'P') {
                if (!augmentation_reader.read_u8(personality_encoding)) {
                    return propagate(context, augmentation_reader);
                }
                if (!valid_pointer_encoding(context, personality_encoding,
                                            augmentation_reader.position() - 1U, false)) {
                    return false;
                }
                DecodedPointer personality;
                if (!decode_pointer(context, augmentation_reader, personality_encoding,
                                    address_size, personality)) {
                    return false;
                }
            } else if (kind == 'R') {
                if (!augmentation_reader.read_u8(fde_encoding)) {
                    return propagate(context, augmentation_reader);
                }
                if (!valid_pointer_encoding(context, fde_encoding,
                                            augmentation_reader.position() - 1U, false)) {
                    return false;
                }
            } else if (kind == 'S') {
                signal_frame = true;
            } else if (kind == 'B' || kind == 'G') {
                continue;
            } else {
                return context.fail(ErrorCode::unsupported_augmentation,
                                    augmentation_reader.position(),
                                    std::string("unsupported CIE augmentation '") +
                                        kind + "'");
            }
        }
        if (augmentation_reader.position() != augmentation_end) {
            return context.fail(ErrorCode::invalid_augmentation_length,
                                augmentation_reader.position(),
                                "CIE augmentation data length mismatch");
        }
        if (!reader.seek(augmentation_end)) {
            return propagate(context, reader);
        }
    }
    std::size_t instruction_count = 0;
    std::size_t expression_instruction_count = 0;
    if (!validate_cfa_instructions(context, reader, address_size, code_alignment,
                                   data_alignment, instruction_count,
                                   expression_instruction_count)) {
        return false;
    }
    if (!reader.at_end()) {
        return context.fail(ErrorCode::invalid_length, reader.position(),
                            "CIE parsing did not consume the declared record");
    }
    cie.offset = record_offset;
    cie.length = body_length;
    cie.version = version;
    cie.address_size = address_size;
    cie.augmentation = std::move(augmentation);
    cie.code_alignment_factor = code_alignment;
    cie.data_alignment_factor = data_alignment;
    cie.return_address_register = return_register;
    cie.has_z_augmentation = has_z;
    cie.fde_pointer_encoding = fde_encoding;
    cie.lsda_pointer_encoding = lsda_encoding;
    cie.personality_pointer_encoding = personality_encoding;
    cie.signal_frame = signal_frame;
    cie.instruction_count = instruction_count;
    cie.expression_instruction_count = expression_instruction_count;
    return true;
}

bool parse_fde(Context& context, Reader& reader, std::uint64_t record_offset,
               std::uint64_t body_length, std::uint64_t cie_pointer_offset,
               const CieRecord& cie, FdeRecord& fde) {
    std::uint32_t cie_pointer = 0;
    if (!reader.read_u32(cie_pointer)) {
        return propagate(context, reader);
    }
    if (cie_pointer == 0U) {
        return context.fail(ErrorCode::invalid_cie_pointer, record_offset,
                            "FDE CIE_pointer is zero");
    }
    if (static_cast<std::uint64_t>(cie_pointer) > cie_pointer_offset) {
        return context.fail(ErrorCode::invalid_cie_pointer, record_offset,
                            "FDE CIE_pointer underflows before section start");
    }
    const std::uint64_t target =
        cie_pointer_offset - static_cast<std::uint64_t>(cie_pointer);
    if (target != cie.offset) {
        return context.fail(ErrorCode::invalid_cie_pointer, record_offset,
                            "FDE CIE_pointer does not reference the selected CIE");
    }
    if ((cie.fde_pointer_encoding & kDwEhPeIndirect) != 0U) {
        return context.fail(ErrorCode::invalid_pointer_encoding,
                            reader.position(),
                            "indirect FDE PC pointer encoding cannot be audited statically");
    }
    DecodedPointer location;
    if (!decode_pointer(context, reader, cie.fde_pointer_encoding, cie.address_size,
                        location)) {
        return false;
    }
    if (!location.absolute) {
        return context.fail(ErrorCode::invalid_pointer_encoding,
                            reader.position(),
                            "FDE PC encoding requires an absolute or PC-relative base");
    }
    std::uint64_t range = 0;
    if (!decode_range(context, reader, cie.fde_pointer_encoding, cie.address_size,
                      range)) {
        return false;
    }
    bool has_lsda = false;
    if (cie.has_z_augmentation) {
        std::uint64_t augmentation_length = 0;
        if (!reader.read_uleb(augmentation_length)) {
            return propagate(context, reader);
        }
        if (augmentation_length > static_cast<std::uint64_t>(
                                      context.limits.max_augmentation_bytes)) {
            return context.fail(ErrorCode::resource_limit, reader.position(),
                                "FDE augmentation data limit exceeded");
        }
        if (augmentation_length > reader.remaining()) {
            return context.fail(ErrorCode::invalid_augmentation_length,
                                reader.position(),
                                "FDE augmentation data extends past record");
        }
        const std::uint64_t augmentation_end = reader.position() + augmentation_length;
        Reader augmentation_reader(reader.data(), reader.size(), reader.position(),
                                   augmentation_end);
        if (cie.lsda_pointer_encoding != kDwEhPeOmit) {
            DecodedPointer lsda;
            if (!decode_pointer(context, augmentation_reader,
                                cie.lsda_pointer_encoding, cie.address_size, lsda)) {
                return false;
            }
            has_lsda = true;
        }
        if (augmentation_reader.position() != augmentation_end) {
            return context.fail(ErrorCode::invalid_augmentation_length,
                                augmentation_reader.position(),
                                "FDE augmentation data length mismatch");
        }
        if (!reader.seek(augmentation_end)) {
            return propagate(context, reader);
        }
    }
    std::uint64_t pc_end = 0;
    if (!checked_add_u64(location.value, range, pc_end)) {
        return context.fail(ErrorCode::invalid_pc_range, record_offset,
                            "FDE PC begin plus range wraps the 64-bit address space");
    }
    std::size_t instruction_count = 0;
    std::size_t expression_instruction_count = 0;
    if (!validate_cfa_instructions(context, reader, cie.address_size,
                                   cie.code_alignment_factor,
                                   cie.data_alignment_factor, instruction_count,
                                   expression_instruction_count)) {
        return false;
    }
    if (!reader.at_end()) {
        return context.fail(ErrorCode::invalid_length, reader.position(),
                            "FDE parsing did not consume the declared record");
    }
    fde.offset = record_offset;
    fde.length = body_length;
    fde.cie_pointer_field_offset = cie_pointer_offset;
    fde.cie_pointer = static_cast<std::uint64_t>(cie_pointer);
    fde.cie_offset = cie.offset;
    fde.pc_begin = location.value;
    fde.pc_range = range;
    fde.pc_end = pc_end;
    fde.has_augmentation = cie.has_z_augmentation;
    fde.has_lsda = has_lsda;
    fde.instruction_count = instruction_count;
    fde.expression_instruction_count = expression_instruction_count;
    return true;
}

bool all_zero(const Context& context, std::uint64_t offset) {
    for (std::uint64_t index = offset; index < context.size; ++index) {
        if (context.data[index] != 0U) {
            return false;
        }
    }
    return true;
}

AuditReport parse_section(Context& context) {
    if (context.data == nullptr || context.size == 0U) {
        (void)context.fail(ErrorCode::empty_section, 0U, "empty .eh_frame section");
        AuditReport result = std::move(context.report);
        return result;
    }
    std::uint64_t position = 0;
    std::size_t record_count = 0;
    std::map<std::uint64_t, std::size_t> cie_by_offset;
    while (position < context.size) {
        if (record_count >= context.limits.max_records) {
            (void)context.fail(ErrorCode::resource_limit, position,
                               "record count limit exceeded");
            break;
        }
        const std::uint64_t record_offset = position;
        Reader record_reader(context.data, context.size, record_offset, context.size);
        std::uint32_t initial_length = 0;
        if (!record_reader.read_u32(initial_length)) {
            (void)propagate(context, record_reader);
            break;
        }
        if (initial_length == 0U) {
            if (!all_zero(context, record_offset)) {
                (void)context.fail(ErrorCode::trailing_data, record_offset,
                                   "nonzero data follows the .eh_frame terminator");
            }
            break;
        }
        std::uint64_t body_length = 0;
        std::uint64_t length_field_size = 4U;
        if (initial_length == 0xffffffffU) {
            length_field_size = 12U;
            if (!record_reader.read_u64(body_length)) {
                (void)propagate(context, record_reader);
                break;
            }
            if (body_length < 4U) {
                (void)context.fail(ErrorCode::invalid_extended_length, record_offset,
                                   "64-bit extended record length is too small");
                break;
            }
        } else {
            body_length = static_cast<std::uint64_t>(initial_length);
            if (body_length < 4U) {
                (void)context.fail(ErrorCode::invalid_length, record_offset,
                                   "record length is too small for a CIE/FDE id");
                break;
            }
        }
        if (body_length > static_cast<std::uint64_t>(context.limits.max_record_bytes)) {
            (void)context.fail(ErrorCode::resource_limit, record_offset,
                               "record byte limit exceeded");
            break;
        }
        std::uint64_t body_start = 0;
        std::uint64_t record_end = 0;
        if (!checked_add_u64(record_offset, length_field_size, body_start) ||
            !checked_add_u64(body_start, body_length, record_end) ||
            record_end > static_cast<std::uint64_t>(context.size)) {
            (void)context.fail(ErrorCode::invalid_length, record_offset,
                               "record length extends past .eh_frame section");
            break;
        }
        Reader body_reader(context.data, context.size, body_start, record_end);
        std::uint32_t record_id = 0;
        if (!body_reader.read_u32(record_id)) {
            (void)propagate(context, body_reader);
            break;
        }
        ++record_count;
        if (record_id == 0U) {
            if (!body_reader.seek(body_start)) {
                (void)propagate(context, body_reader);
                break;
            }
            CieRecord cie;
            if (!parse_cie(context, body_reader, record_offset, body_length, cie)) {
                break;
            }
            const std::size_t index = context.report.cies.size();
            context.report.cies.push_back(std::move(cie));
            cie_by_offset.emplace(record_offset, index);
        } else {
            const std::uint64_t cie_pointer_offset = body_start;
            if (!body_reader.seek(body_start)) {
                (void)propagate(context, body_reader);
                break;
            }
            if (static_cast<std::uint64_t>(record_id) > cie_pointer_offset) {
                (void)context.fail(ErrorCode::invalid_cie_pointer, record_offset,
                                   "FDE CIE_pointer underflows before section start");
                break;
            }
            const std::uint64_t target =
                cie_pointer_offset - static_cast<std::uint64_t>(record_id);
            const auto found = cie_by_offset.find(target);
            if (found == cie_by_offset.end()) {
                (void)context.fail(ErrorCode::invalid_cie_pointer, record_offset,
                                   "FDE CIE_pointer does not reference a parsed CIE");
                break;
            }
            FdeRecord fde;
            if (!parse_fde(context, body_reader, record_offset, body_length,
                           cie_pointer_offset, context.report.cies[found->second],
                           fde)) {
                break;
            }
            context.report.fdes.push_back(std::move(fde));
        }
        position = record_end;
    }
    if (!context.failed && context.report.cies.empty()) {
        (void)context.fail(ErrorCode::empty_section, 0U,
                           ".eh_frame contains no CIE records");
    }
    AuditReport result = std::move(context.report);
    return result;
}

}

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::none:
            return "none";
        case ErrorCode::empty_section:
            return "empty_section";
        case ErrorCode::truncated:
            return "truncated";
        case ErrorCode::invalid_length:
            return "invalid_length";
        case ErrorCode::invalid_extended_length:
            return "invalid_extended_length";
        case ErrorCode::invalid_cie_id:
            return "invalid_cie_id";
        case ErrorCode::unsupported_version:
            return "unsupported_version";
        case ErrorCode::unsupported_address_size:
            return "unsupported_address_size";
        case ErrorCode::invalid_augmentation:
            return "invalid_augmentation";
        case ErrorCode::unsupported_augmentation:
            return "unsupported_augmentation";
        case ErrorCode::invalid_augmentation_length:
            return "invalid_augmentation_length";
        case ErrorCode::invalid_pointer_encoding:
            return "invalid_pointer_encoding";
        case ErrorCode::invalid_cie_pointer:
            return "invalid_cie_pointer";
        case ErrorCode::invalid_pc_range:
            return "invalid_pc_range";
        case ErrorCode::arithmetic_overflow:
            return "arithmetic_overflow";
        case ErrorCode::invalid_leb128:
            return "invalid_leb128";
        case ErrorCode::invalid_register:
            return "invalid_register";
        case ErrorCode::invalid_cfa_instruction:
            return "invalid_cfa_instruction";
        case ErrorCode::state_stack_underflow:
            return "state_stack_underflow";
        case ErrorCode::state_stack_overflow:
            return "state_stack_overflow";
        case ErrorCode::state_stack_unbalanced:
            return "state_stack_unbalanced";
        case ErrorCode::invalid_expression:
            return "invalid_expression";
        case ErrorCode::expression_stack_underflow:
            return "expression_stack_underflow";
        case ErrorCode::expression_stack_overflow:
            return "expression_stack_overflow";
        case ErrorCode::expression_instruction_limit:
            return "expression_instruction_limit";
        case ErrorCode::expression_loop:
            return "expression_loop";
        case ErrorCode::expression_deref_unsafe:
            return "expression_deref_unsafe";
        case ErrorCode::expression_branch_target:
            return "expression_branch_target";
        case ErrorCode::unsupported_expression:
            return "unsupported_expression";
        case ErrorCode::resource_limit:
            return "resource_limit";
        case ErrorCode::trailing_data:
            return "trailing_data";
    }
    return "unknown";
}

EhFrameAuditor::EhFrameAuditor(Limits limits) noexcept : limits_(limits) {}

AuditReport EhFrameAuditor::audit(ByteView section) const {
    Context context{section.data, section.size, limits_, AuditReport{}, false};
    return parse_section(context);
}

AuditReport EhFrameAuditor::audit(const void* data, std::size_t size) const {
    return audit(ByteView(static_cast<const std::uint8_t*>(data), size));
}

AuditReport EhFrameAuditor::audit(
    const std::vector<std::uint8_t>& section) const {
    return audit(ByteView(section.data(), section.size()));
}

AuditReport audit_eh_frame(ByteView section, Limits limits) {
    return EhFrameAuditor(limits).audit(section);
}

}
