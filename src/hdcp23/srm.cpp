#include "hdcp23/srm.hpp"

#include <limits>

namespace hdcp23 {

ByteVector SrmMessage::signed_body() const {
    if (vrls.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw ProtocolError("too many SRM VRL generations");
    }
    ByteWriter writer;
    writer.write_u8(srm_id);
    writer.write_u16_be(version);
    writer.write_u16_be(static_cast<std::uint16_t>(vrls.size()));

    for (const SrmVrl& vrl : vrls) {
        if (vrl.receiver_ids.size() > std::numeric_limits<std::uint16_t>::max()) {
            throw ProtocolError("too many receivers in one VRL");
        }
        writer.write_u16_be(vrl.generation);
        writer.write_u16_be(static_cast<std::uint16_t>(vrl.receiver_ids.size()));
        for (const ReceiverId& id : vrl.receiver_ids) {
            writer.write_fixed(id);
        }
    }
    return writer.take();
}

ByteVector SrmMessage::encode() const {
    if (signature.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw ProtocolError("SRM signature exceeds uint16 length");
    }
    ByteWriter writer;
    writer.write_bytes(signed_body());
    writer.write_u16_be(static_cast<std::uint16_t>(signature.size()));
    writer.write_bytes(signature);
    return writer.take();
}

SrmMessage SrmMessage::decode(const ByteVector& bytes) {
    ByteReader reader(bytes);
    SrmMessage message;
    message.srm_id = reader.read_u8();
    message.version = reader.read_u16_be();
    const std::uint16_t vrl_count = reader.read_u16_be();

    for (std::uint16_t generation_index = 0; generation_index < vrl_count; ++generation_index) {
        SrmVrl vrl;
        vrl.generation = reader.read_u16_be();
        const std::uint16_t receiver_count = reader.read_u16_be();
        vrl.receiver_ids.resize(receiver_count);
        for (ReceiverId& id : vrl.receiver_ids) {
            id = reader.read_fixed<kReceiverIdLength>();
        }
        message.vrls.push_back(std::move(vrl));
    }

    const std::uint16_t signature_length = reader.read_u16_be();
    message.signature = reader.read_bytes(signature_length);
    if (!reader.eof()) {
        throw ProtocolError("trailing bytes after SRM v2 message");
    }
    return message;
}

SrmStore::SrmStore(SrmSignatureVerifier verifier) : verifier_(std::move(verifier)) {}

Status SrmStore::ingest(const ByteVector& raw_srm) {
    SrmMessage message;
    try {
        message = SrmMessage::decode(raw_srm);
    } catch (const ProtocolError& error) {
        return Status::failure(ErrorCode::MalformedMessage, error.what());
    }
    return ingest(message);
}

Status SrmStore::ingest(const SrmMessage& srm) {
    if (srm.srm_id != kSrmIdHdcp2) {
        return Status::failure(ErrorCode::MalformedMessage, "unsupported SRM_ID");
    }
    if (!verifier_) {
        return Status::failure(ErrorCode::SrmVerificationFailed, "no SRM signature verifier");
    }

    const ByteVector signed_body = srm.signed_body();
    bool signature_valid = false;
    try {
        signature_valid = verifier_(signed_body, srm.signature);
    } catch (...) {
        return Status::failure(ErrorCode::SrmVerificationFailed, "SRM verifier callback threw");
    }
    if (!signature_valid) {
        return Status::failure(ErrorCode::SrmVerificationFailed, "SRM signature verification failed");
    }
    return install_verified(srm);
}

Status SrmStore::install_verified(const SrmMessage& srm) {
    if (has_srm_ && srm.version <= current_version_) {
        return Status::failure(ErrorCode::SrmVersionRollback,
                              "SRM version is not strictly increasing");
    }

    for (const SrmVrl& vrl : srm.vrls) {
        for (const ReceiverId& id : vrl.receiver_ids) {
            revoked_ids_.insert(id);
        }
    }
    current_version_ = srm.version;
    latest_srm_ = srm;
    has_srm_ = true;
    return Status::success();
}

bool SrmStore::is_revoked(const ReceiverId& receiver_id) const {
    return revoked_ids_.find(receiver_id) != revoked_ids_.end();
}

void SrmStore::clear() {
    revoked_ids_.clear();
    current_version_ = 0;
    latest_srm_ = SrmMessage{};
    has_srm_ = false;
}

}  // namespace hdcp23
