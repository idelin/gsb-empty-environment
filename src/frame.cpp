#include "wmbus/frame.hpp"

namespace wmbus {

std::uint16_t packFcl(bool moreFragments, bool mcld, bool mld, bool kiPresent,
                      bool mcrPresent, std::uint16_t fragmentId) {
    std::uint16_t raw = 0;
    if (moreFragments) {
        raw |= kFclMf;
    }
    if (mcld) {
        raw |= kFclMcld;
    }
    if (mld) {
        raw |= kFclMld;
    }
    if (kiPresent) {
        raw |= kFclKld;
    }
    if (mcrPresent) {
        raw |= kFclMcrd;
    }
    raw |= (fragmentId & kFclFidMask);
    return raw;
}

FclInfo decodeFcl(std::uint16_t raw) {
    FclInfo info;
    info.raw = raw;
    info.mf = (raw & kFclMf) != 0;
    info.mcld = (raw & kFclMcld) != 0;
    info.mld = (raw & kFclMld) != 0;
    info.kld = (raw & kFclKld) != 0;
    info.mcrd = (raw & kFclMcrd) != 0;
    info.fid = static_cast<std::uint16_t>(raw & kFclFidMask);
    return info;
}

std::uint16_t packConfig(const ConfigField& config) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(static_cast<std::uint8_t>(config.mode)) << 8) |
        static_cast<std::uint16_t>(config.blocks));
}

ConfigField unpackConfig(std::uint16_t raw) {
    ConfigField config;
    config.mode = static_cast<SecurityMode>(static_cast<Byte>((raw >> 8) & 0xFFu));
    config.blocks = static_cast<Byte>(raw & 0xFFu);
    return config;
}

DeviceAddress DllHeader::address() const {
    DeviceAddress result;
    if (mField.size() == 2) {
        result.m[0] = mField[0];
        result.m[1] = mField[1];
    }
    if (aField.size() == 6) {
        for (std::size_t i = 0; i < 6; ++i) {
            result.a[i] = aField[i];
        }
    }
    return result;
}

bool peekDeviceAddress(ByteView raw, DeviceAddress* address) {
    if (address == nullptr || raw.size() < kDllHeaderSize) {
        return false;
    }
    address->m[0] = raw[2];
    address->m[1] = raw[3];
    for (std::size_t i = 0; i < 6; ++i) {
        address->a[i] = raw[4 + i];
    }
    return true;
}

Result<Frame> parseFrame(ByteView raw) {
    if (raw.size() < kDllHeaderSize) {
        return Err::BufferTooShort;
    }

    Frame frame;
    frame.raw = Bytes(raw.begin(), raw.end());

    const Byte lField = raw[0];
    // L-field semantics (EN 13757): L counts all octets following the L byte.
    if (static_cast<std::size_t>(1) + lField != raw.size()) {
        return Err::BadLField;
    }
    // C(1) + M(2) + A(6) are mandatory after L.
    if (lField < 9) {
        return Err::BadLField;
    }

    frame.dll.lField = lField;
    frame.dll.cField = raw[1];
    frame.dll.mField = Bytes(raw.data() + 2, raw.data() + 4);
    frame.dll.aField = Bytes(raw.data() + 4, raw.data() + 10);

    Reader reader(raw);
    // Advance past L, C, M, A (10 bytes total).
    if (reader.readBytes(kDllHeaderSize) == nullptr) {
        return Err::BufferTooShort;
    }

    const Byte nextCi = reader.readU8();
    if (reader.failed()) {
        return Err::BufferTooShort;
    }

    if (nextCi == kCiAfl) {
        frame.hasAfl = true;
        frame.afl.ci = kCiAfl;

        const Byte afll = reader.readU8();
        if (reader.failed()) {
            return Err::BufferTooShort;
        }
        frame.afl.afll = afll;

        const std::uint16_t fclRaw = reader.readBe16();
        if (reader.failed()) {
            return Err::BufferTooShort;
        }
        frame.afl.fcl = decodeFcl(fclRaw);
        const FclInfo& fcl = frame.afl.fcl;

        if (fcl.kld) {
            const Byte* ki = reader.readBytes(kAflKiSize);
            if (ki == nullptr) {
                return Err::BufferTooShort;
            }
            frame.afl.hasKi = true;
            frame.afl.keyId = ki[0];
            frame.afl.keyVersion = ki[1];
        }

        if (fcl.mcrd) {
            frame.afl.hasMcr = true;
            frame.afl.mcr = reader.readBe32();
            if (reader.failed()) {
                return Err::BufferTooShort;
            }
        }

        const Byte* mac = reader.readBytes(kAflMacSize);
        if (mac == nullptr) {
            // Truncated AFL: the 8-byte authentication tag is missing.
            return Err::AflMissingMac;
        }
        frame.afl.hasMac = true;
        frame.afl.mac = Bytes(mac, mac + kAflMacSize);

        const std::size_t expectedAfll =
            2u + (fcl.kld ? kAflKiSize : 0u) +
            (fcl.mcrd ? kAflMcrSize : 0u) + kAflMacSize;
        if (static_cast<std::size_t>(afll) != expectedAfll) {
            return Err::BadAflLength;
        }
    } else {
        // No AFL: this byte is the transport layer CI.
        frame.tpl.ci = nextCi;
    }

    if (frame.hasAfl) {
        frame.tpl.ci = reader.readU8();
        if (reader.failed()) {
            return Err::BufferTooShort;
        }
    }
    // When there is no AFL, the CI byte consumed above is the TPL CI.

    frame.tpl.acc = reader.readU8();
    frame.tpl.status = reader.readU8();
    const std::uint16_t configRaw = reader.readBe16();
    if (reader.failed()) {
        return Err::BufferTooShort;
    }
    frame.tpl.configRaw = configRaw;
    frame.tpl.config = unpackConfig(configRaw);
    frame.tpl.longHeader = (frame.tpl.ci == kCiTplLong);

    const SecurityMode mode = frame.tpl.config.mode;
    if (mode != SecurityMode::Plain && mode != SecurityMode::Mode5 &&
        mode != SecurityMode::Mode7) {
        return Err::UnsupportedSecurityMode;
    }

    frame.payloadOffset = reader.position();
    const std::size_t payloadSize = raw.size() - frame.payloadOffset;
    const std::size_t expectedPayload =
        static_cast<std::size_t>(frame.tpl.config.blocks) * 16u;

    if (mode == SecurityMode::Plain) {
        if (frame.tpl.config.blocks != 0) {
            return Err::BadConfigField;
        }
    } else {
        if (frame.tpl.config.blocks == 0) {
            return Err::BadConfigField;
        }
        if (payloadSize != expectedPayload) {
            return Err::LengthMismatch;
        }
    }

    return Result<Frame>(std::move(frame));
}

Result<Bytes> buildFrame(const FrameBuildSpec& spec) {
    if (spec.address.m.size() != 2 || spec.address.a.size() != 6) {
        return Err::InvalidArgument;
    }

    const SecurityMode mode = spec.config.mode;
    if (mode != SecurityMode::Plain && mode != SecurityMode::Mode5 &&
        mode != SecurityMode::Mode7) {
        return Err::UnsupportedSecurityMode;
    }
    if (mode == SecurityMode::Plain) {
        if (spec.config.blocks != 0) {
            return Err::BadConfigField;
        }
    } else {
        if (spec.config.blocks == 0 ||
            spec.payload.size() != static_cast<std::size_t>(spec.config.blocks) * 16u) {
            return Err::LengthMismatch;
        }
    }

    if (spec.hasAfl) {
        const AflHeader& afl = spec.afl;
        const FclInfo& fcl = afl.fcl;
        if (fcl.mcrd && !afl.hasMcr) {
            return Err::InvalidArgument;
        }
        if (!afl.hasMac || afl.mac.size() != kAflMacSize) {
            return Err::AflMissingMac;
        }
        if ((fcl.fid & kFclFidMask) != fcl.fid) {
            return Err::InvalidArgument;
        }
    }

    Writer writer;
    writer.writeU8(0); // L-field placeholder, patched at the end
    writer.writeU8(spec.cField);
    writer.writeBytes(spec.address.m.data(), spec.address.m.size());
    writer.writeBytes(spec.address.a.data(), spec.address.a.size());

    if (spec.hasAfl) {
        const AflHeader& afl = spec.afl;
        const FclInfo& fcl = afl.fcl;
        const Byte afll = static_cast<Byte>(
            2u + (fcl.kld ? kAflKiSize : 0u) +
            (fcl.mcrd ? kAflMcrSize : 0u) + kAflMacSize);

        writer.writeU8(kCiAfl);
        writer.writeU8(afll);
        writer.writeBe16(packFcl(fcl.mf, fcl.mcld, fcl.mld, fcl.kld,
                                 fcl.mcrd, fcl.fid));
        if (fcl.kld) {
            writer.writeU8(afl.keyId);
            writer.writeU8(afl.keyVersion);
        }
        if (fcl.mcrd) {
            writer.writeBe32(afl.mcr);
        }
        writer.writeBytes(afl.mac.data(), afl.mac.size());
    }

    writer.writeU8(spec.tplCi);
    writer.writeU8(spec.acc);
    writer.writeU8(spec.status);
    writer.writeBe16(packConfig(spec.config));
    writer.writeView(spec.payload);

    Bytes frame = writer.take();
    if (frame.size() > 256) {
        return Err::FrameTooLarge;
    }
    const std::size_t lValue = frame.size() - 1;
    if (lValue < 9 || lValue > 0xFFu) {
        return Err::FrameTooLarge;
    }
    frame[0] = static_cast<Byte>(lValue);
    return Result<Bytes>(std::move(frame));
}

} // namespace wmbus
