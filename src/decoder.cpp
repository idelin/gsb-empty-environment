#include "cetverify/decoder.hpp"

#include <cstdint>

namespace cet {
namespace {

using Byte = std::uint8_t;

class Reader {
public:
    Reader(const Byte* data, std::size_t size)
        : data_(data), size_(size), pos_(0) {}

    bool fetch(Byte& value) {
        if (pos_ >= size_) {
            return false;
        }
        value = data_[pos_++];
        return true;
    }

    bool peek(Byte& value) const {
        if (pos_ >= size_) {
            return false;
        }
        value = data_[pos_];
        return true;
    }

    std::size_t position() const noexcept { return pos_; }

private:
    const Byte* data_;
    std::size_t size_;
    std::size_t pos_;
};

bool contains(const Byte* values, std::size_t count, Byte value) {
    for (std::size_t i = 0; i < count; ++i) {
        if (values[i] == value) {
            return true;
        }
    }
    return false;
}

bool noModRmOneByte(Byte opcode) {
    if ((opcode >= 0x50U && opcode <= 0x5FU) ||
        (opcode >= 0x90U && opcode <= 0x9FU) ||
        opcode == 0xA4U || opcode == 0xA5U || opcode == 0xA6U ||
        opcode == 0xA7U || opcode == 0xAAU || opcode == 0xACU ||
        opcode == 0xADU || opcode == 0xAEU || opcode == 0xAFU) {
        return true;
    }
    static const Byte table[] = {
        0x06, 0x07, 0x0E, 0x16, 0x17, 0x1E, 0x1F, 0x27, 0x2F, 0x37,
        0x3F, 0x60, 0x61, 0x6A, 0x6B, 0x70, 0x71, 0x72, 0x73,
        0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x7B, 0x7C, 0x7D,
        0x7E, 0x7F, 0x9A, 0xA8, 0xC2, 0xC3, 0xC8, 0xC9, 0xCA, 0xCB,
        0xCC, 0xCD, 0xCE, 0xD4, 0xD5, 0xD7, 0xE0, 0xE1, 0xE2, 0xE3,
        0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEB, 0xEC, 0xED, 0xEE,
        0xEF, 0xF4, 0xF5, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD};
    return contains(table, sizeof(table), opcode);
}

bool oneByteImm8(Byte opcode) {
    static const Byte table[] = {
        0x6A, 0x6B, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75,
        0x76, 0x77, 0x78, 0x79, 0x7A, 0x7B, 0x7C, 0x7D, 0x7E, 0x7F,
        0x80, 0x83, 0xA8, 0xC0, 0xC1, 0xC6, 0xCD, 0xD4, 0xD5, 0xEB};
    return contains(table, sizeof(table), opcode);
}

bool oneByteImm16(Byte opcode) {
    static const Byte table[] = {0x68, 0xC2, 0xC8, 0xCA};
    return contains(table, sizeof(table), opcode);
}

bool oneByteImm32(Byte opcode) {
    static const Byte table[] = {0x68, 0xA9, 0xE8, 0xE9};
    return contains(table, sizeof(table), opcode);
}

bool oneByteImmZ(Byte opcode) {
    static const Byte table[] = {
        0x04, 0x0C, 0x24, 0x25, 0x2C, 0x34, 0x35, 0x3C, 0x3D,
        0x81, 0x82, 0xC7, 0xE4, 0xE5, 0xE6, 0xE7};
    return contains(table, sizeof(table), opcode);
}

bool oneByteMovImm(Byte opcode) {
    return opcode >= 0xB8 && opcode <= 0xBF;
}

bool badLongModeOpcode(Byte opcode) {
    static const Byte table[] = {
        0x06, 0x07, 0x0E, 0x16, 0x17, 0x1E, 0x1F, 0x27, 0x2F,
        0x37, 0x3F, 0x60, 0x61, 0x9A, 0xCE, 0xD4, 0xD5, 0xD6,
        0xEA};
    return contains(table, sizeof(table), opcode);
}

bool noModRmTwoByte(Byte opcode) {
    static const Byte table[] = {
        0x05, 0x07, 0x08, 0x09, 0x0B, 0x34, 0x35, 0x37,
        0x77, 0xA2, 0xAA, 0xA8, 0xA9, 0xAB, 0xB8, 0xB9, 0xBA,
        0xC1, 0xC2, 0xC3, 0xC8, 0xC9, 0xCC, 0xD6};
    return contains(table, sizeof(table), opcode);
}

bool twoByteRel8(Byte opcode) {
    return opcode >= 0x70 && opcode <= 0x7F;
}

bool twoByteImm8(Byte opcode) {
    static const Byte table[] = {
        0x71, 0x72, 0x73, 0xBA, 0xC2, 0xC4, 0xC5, 0xC7};
    return contains(table, sizeof(table), opcode);
}

DecodeStatus consumeImmediate(Reader& reader, bool operand64,
                              bool operand16, std::size_t bytes) {
    std::size_t width = bytes;
    if (width == 0U) {
        if (operand64) {
            width = 8;
        } else if (operand16) {
            width = 2;
        } else {
            width = 4;
        }
    }
    Byte ignored = 0;
    for (std::size_t i = 0; i < width; ++i) {
        if (!reader.fetch(ignored)) {
            return DecodeStatus::Truncated;
        }
    }
    return DecodeStatus::Ok;
}

DecodeStatus consumeModRm(Reader& reader, bool address16,
                          bool& indirectCallOrJump, bool& rstorSsp,
                          Byte& reg_field) {
    Byte modrm = 0;
    if (!reader.fetch(modrm)) {
        return DecodeStatus::Truncated;
    }
    const Byte mod = static_cast<Byte>(modrm >> 6U);
    const Byte reg = static_cast<Byte>((modrm >> 3U) & 0x7U);
    reg_field = reg;
    const Byte rm = static_cast<Byte>(modrm & 0x7U);

    if (mod != 3U && rm == 4U) {
        Byte sib = 0;
        if (!reader.fetch(sib)) {
            return DecodeStatus::Truncated;
        }
        const Byte sib_base = static_cast<Byte>(sib & 0x7U);
        if (mod == 0U && sib_base == 5U) {
            for (int i = 0; i < 4; ++i) {
                Byte ignored = 0;
                if (!reader.fetch(ignored)) {
                    return DecodeStatus::Truncated;
                }
            }
        }
    }

    if (mod == 0U && rm == 5U) {
        for (int i = 0; i < 4; ++i) {
            Byte ignored = 0;
            if (!reader.fetch(ignored)) {
                return DecodeStatus::Truncated;
            }
        }
    } else if (mod == 1U) {
        Byte ignored = 0;
        if (!reader.fetch(ignored)) {
            return DecodeStatus::Truncated;
        }
    } else if (mod == 2U) {
        const std::size_t width = address16 ? 2U : 4U;
        for (std::size_t i = 0; i < width; ++i) {
            Byte ignored = 0;
            if (!reader.fetch(ignored)) {
                return DecodeStatus::Truncated;
            }
        }
    }

    indirectCallOrJump = (reg == 2U || reg == 4U);
    rstorSsp = (mod != 3U && reg == 5U);
    return DecodeStatus::Ok;
}

}  // namespace

DecodeStatus decodeInstruction(const Byte* bytes, std::size_t available,
                               DecodedInsn& out) {
    out = DecodedInsn{};
    Reader reader(bytes, available);

    bool prefix_66 = false;
    bool prefix_67 = false;
    bool prefix_f3 = false;
    bool prefix_3e = false;
    bool rex_w = false;
    Byte current = 0;

    for (int i = 0; i < 15; ++i) {
        if (!reader.peek(current)) {
            return DecodeStatus::Truncated;
        }
        if (current == 0x66U) {
            prefix_66 = true;
        } else if (current == 0x67U) {
            prefix_67 = true;
        } else if (current == 0xF3U) {
            prefix_f3 = true;
        } else if (current == 0xF2U) {
            // F2 prefix: consumed, does not change instruction length.
        } else if (current == 0x3EU) {
            prefix_3e = true;
        } else if (current >= 0x40U && current <= 0x4FU) {
            rex_w = (current & 0x8U) != 0U;
        } else if (current == 0x26U || current == 0x2EU ||
                   current == 0x36U || current == 0x64U ||
                   current == 0x65U || current == 0xF0U) {
            // Segment and lock prefixes: consumed, do not alter length.
        } else {
            break;
        }
        if (!reader.fetch(current)) {
            return DecodeStatus::Truncated;
        }
    }

    if (!reader.fetch(current)) {
        return DecodeStatus::Truncated;
    }

    bool two_byte = false;
    if (current == 0x0FU) {
        two_byte = true;
        if (!reader.fetch(current)) {
            return DecodeStatus::Truncated;
        }

        if (current == 0x38U || current == 0x3AU) {
            const Byte map_opcode = current;
            if (!reader.fetch(current)) {
                return DecodeStatus::Truncated;
            }
            const Byte sub_opcode = current;
            bool indirect = false;
            bool rstor = false;
            Byte reg_field = 0;
            DecodeStatus status =
                consumeModRm(reader, prefix_67, indirect, rstor, reg_field);
            if (status != DecodeStatus::Ok) {
                return status;
            }
            if (map_opcode == 0x38U) {
                if (prefix_66 && sub_opcode == 0xF5U) {
                    out.wruss = rex_w;
                } else if (!prefix_66 &&
                           (sub_opcode == 0xF6U ||
                            sub_opcode == 0xF7U)) {
                    out.wrss = rex_w;
                }
            }
            if (map_opcode == 0x3AU) {
                Byte ignored = 0;
                if (!reader.fetch(ignored)) {
                    return DecodeStatus::Truncated;
                }
            }
            out.length = reader.position();
            return DecodeStatus::Ok;
        }
    }

    if (two_byte) {
        if (current == 0x0FU) {
            return DecodeStatus::UnsupportedEncoding;  // 3DNow!
        }
        if (noModRmTwoByte(current)) {
            if (twoByteRel8(current)) {
                Byte ignored = 0;
                if (!reader.fetch(ignored)) {
                    return DecodeStatus::Truncated;
                }
            }
            out.length = reader.position();
            return DecodeStatus::Ok;
        }

        if (current == 0x1EU) {
            Byte modrm = 0;
            if (!reader.fetch(modrm)) {
                return DecodeStatus::Truncated;
            }
            if (prefix_f3 && modrm == 0xFAU) {
                out.endbr64 = true;
            }
            out.length = reader.position();
            return DecodeStatus::Ok;
        }

        bool indirect = false;
        bool rstor = false;
        Byte reg_field = 0;
        DecodeStatus status =
            consumeModRm(reader, prefix_67, indirect, rstor, reg_field);
        if (status != DecodeStatus::Ok) {
            return status;
        }
        if (current == 0x01U && prefix_f3 && rstor) {
            out.rstor_ssp = true;
        }
        if (twoByteImm8(current)) {
            Byte ignored = 0;
            if (!reader.fetch(ignored)) {
                return DecodeStatus::Truncated;
            }
        }
        out.length = reader.position();
        return DecodeStatus::Ok;
    }

    if (current == 0xC4U || current == 0xC5U || current == 0x62U ||
        current == 0xD6U) {
        return DecodeStatus::UnsupportedEncoding;  // VEX/EVEX or invalid
    }
    if (badLongModeOpcode(current)) {
        return DecodeStatus::InvalidEncoding;
    }

    if (noModRmOneByte(current)) {
        if (oneByteImm8(current)) {
            DecodeStatus status =
                consumeImmediate(reader, rex_w, prefix_66, 1);
            if (status != DecodeStatus::Ok) {
                return status;
            }
        } else if (oneByteImm16(current)) {
            DecodeStatus status =
                consumeImmediate(reader, rex_w, prefix_66, 2);
            if (status != DecodeStatus::Ok) {
                return status;
            }
        } else if (oneByteImm32(current)) {
            DecodeStatus status =
                consumeImmediate(reader, rex_w, prefix_66, 4);
            if (status != DecodeStatus::Ok) {
                return status;
            }
        } else if (oneByteImmZ(current)) {
            DecodeStatus status =
                consumeImmediate(reader, rex_w, prefix_66, 0);
            if (status != DecodeStatus::Ok) {
                return status;
            }
        }
        out.length = reader.position();
        return DecodeStatus::Ok;
    }

    if (oneByteMovImm(current)) {
        const std::size_t width = rex_w ? 8U : (prefix_66 ? 2U : 4U);
        DecodeStatus status =
            consumeImmediate(reader, rex_w, prefix_66, width);
        if (status != DecodeStatus::Ok) {
            return status;
        }
        out.length = reader.position();
        return DecodeStatus::Ok;
    }

    bool indirect = false;
    bool rstor = false;
    Byte reg_field = 0;
    DecodeStatus status =
        consumeModRm(reader, prefix_67, indirect, rstor, reg_field);
    if (status != DecodeStatus::Ok) {
        return status;
    }

    if (current == 0xFFU && prefix_3e && indirect) {
        out.notrack_indirect = true;
    }

    if (oneByteImm8(current)) {
        DecodeStatus imm_status =
            consumeImmediate(reader, rex_w, prefix_66, 1);
        if (imm_status != DecodeStatus::Ok) {
            return imm_status;
        }
    } else if (oneByteImmZ(current)) {
        DecodeStatus imm_status =
            consumeImmediate(reader, rex_w, prefix_66, 0);
        if (imm_status != DecodeStatus::Ok) {
            return imm_status;
        }
    } else if (current == 0xF6U &&
               (reg_field == 0U || reg_field == 1U)) {
        DecodeStatus imm_status =
            consumeImmediate(reader, rex_w, prefix_66, 1);
        if (imm_status != DecodeStatus::Ok) {
            return imm_status;
        }
    } else if (current == 0xF7U && reg_field == 0U) {
        DecodeStatus imm_status =
            consumeImmediate(reader, rex_w, prefix_66, 0);
        if (imm_status != DecodeStatus::Ok) {
            return imm_status;
        }
    } else if (current == 0xF7U && reg_field == 1U) {
        DecodeStatus imm_status =
            consumeImmediate(reader, rex_w, prefix_66, 1);
        if (imm_status != DecodeStatus::Ok) {
            return imm_status;
        }
    }

    out.length = reader.position();
    return DecodeStatus::Ok;
}

}  // namespace cet
