#include "sshv/kexinit.hpp"

#include <algorithm>

namespace sshv {

Error parseKexInit(ByteView payload, KexInitMessage& out) {
    if (payload.empty()) {
        return Error::KexInitTruncated;
    }
    if (payload[0] != static_cast<std::uint8_t>(SSH_MSG_KEXINIT)) {
        return Error::KexInitMalformed;
    }

    ByteReader reader(payload.sub(1));
    KexInitMessage message;

    ByteView cookieView;
    if (!reader.readBytes(message.cookie.size(), cookieView)) {
        return Error::KexInitTruncated;
    }
    std::copy(cookieView.ptr, cookieView.ptr + cookieView.len, message.cookie.begin());

    for (std::size_t i = 0; i < AlgorithmLists::kListCount; ++i) {
        const Error result = readNameList(reader, message.algorithms.listAt(i));
        if (result != Error::Ok) {
            return result;
        }
    }

    std::uint8_t firstFollows = 0;
    if (!reader.readU8(firstFollows)) {
        return Error::KexInitTruncated;
    }
    message.firstKexPacketFollows = (firstFollows != 0);

    if (!reader.readU32(message.reserved)) {
        return Error::KexInitTruncated;
    }

    if (!reader.eof()) {
        return Error::KexInitMalformed;
    }

    out = std::move(message);
    return Error::Ok;
}

std::vector<std::uint8_t> encodeKexInitPayload(const KexInitMessage& message) {
    ByteWriter writer;
    writer.writeU8(static_cast<std::uint8_t>(SSH_MSG_KEXINIT));
    writer.writeBytes(message.cookie.data(), message.cookie.size());

    for (std::size_t i = 0; i < AlgorithmLists::kListCount; ++i) {
        writeNameList(writer, message.algorithms.listAt(i));
    }

    writer.writeU8(static_cast<std::uint8_t>(message.firstKexPacketFollows ? 1 : 0));
    writer.writeU32(message.reserved);
    return writer.takeBuffer();
}

std::vector<std::uint8_t> buildKexInitFrame(const KexInitMessage& message,
                                           std::size_t blockSize) {
    const std::vector<std::uint8_t> payload = encodeKexInitPayload(message);
    return PacketBuilder::build(ByteView(payload), blockSize);
}

}  // namespace sshv
