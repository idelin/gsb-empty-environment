#include "dmrpsync/superframe.hpp"

#include "dmrpsync/aes256_ofb.hpp"

namespace dmrpsync {

DmrSender::DmrSender(const KeyRegistry& registry, uint16_t keyId,
                     uint32_t seedMi)
    : registry_(registry), keyId_(keyId), seedMi_(seedMi), clock_(seedMi) {}

Bytes DmrSender::callPiHeader() const {
    return piHeaderForMi(seedMi_);
}

Bytes DmrSender::piHeaderForMi(uint32_t mi) const {
    PiHeader header;
    header.version = PiHeader::WIRE_VERSION;
    header.algorithmId = ALG_AES256;
    header.keyId = keyId_;
    header.mi = mi;
    return header.serialize();
}

Bytes DmrSender::cryptVoice(const Bytes& key, uint32_t mi,
                            const Bytes& voice) {
    if (key.size() != AES256_KEY_BYTES) {
        return {};
    }
    uint8_t iv[AES_BLOCK_BYTES];
    miToIv(mi, iv);
    return aes256OfbCrypt(key.data(), iv, voice.data(), voice.size());
}

SuperframeFrame DmrSender::buildFrame(uint32_t seq, uint32_t mi,
                                      const Bytes& voicePlain) const {
    SuperframeFrame frame;
    frame.seq = seq;
    frame.mi = mi;

    const Bytes* key = registry_.find(keyId_);
    if (key != nullptr) {
        frame.cipherVoice = cryptVoice(*key, mi, voicePlain);
    }

    for (uint8_t index = 0; index < MI_SHARD_COUNT; ++index) {
        EmbFragment fragment;
        fragment.index = index;
        fragment.total = EmbFragment::SHARD_TOTAL;
        fragment.miShard = EmbFragment::shardOf(mi, index);
        fragment.superframeSeq = seq;
        frame.fragments[index] = fragment;
        frame.fragmentWire[index] = fragment.serialize();
    }
    return frame;
}

SuperframeFrame DmrSender::encodeAt(uint32_t seq,
                                    const Bytes& voicePlain) const {
    const uint32_t mi = MiLfsr::advanceN(seedMi_, seq);
    return buildFrame(seq, mi, voicePlain);
}

SuperframeFrame DmrSender::encodeNext(const Bytes& voicePlain) {
    const uint32_t seq = clock_.frameIndex();
    const uint32_t mi = clock_.currentMi();
    SuperframeFrame frame = buildFrame(seq, mi, voicePlain);
    clock_.advanceBoundary(); // 360 ms boundary: roll MI once
    return frame;
}

DmrSyncReceiver::DmrSyncReceiver(const KeyRegistry& registry,
                                 uint8_t requiredAlgorithm)
    : registry_(registry), requiredAlgorithm_(requiredAlgorithm) {}

void DmrSyncReceiver::reset() {
    reassembler_.reset();
    piAccepted_ = false;
    pi_ = PiHeader{};
    pendingPiMi_ = false;
    pendingPiMiValue_ = 0;
    anchored_ = false;
    acquired_ = false;
    lastSeq_ = 0;
    lastMi_ = 0;
    seenMi_.clear();
    lastStatus_ = Status::success();
}

Status DmrSyncReceiver::ingestPi(const uint8_t* bytes, size_t length) {
    PiHeader header;
    Status status = PiHeader::parse(bytes, length, header);
    if (!status.ok()) {
        lastStatus_ = status;
        return status;
    }
    return ingestPi(header);
}

Status DmrSyncReceiver::ingestPi(const PiHeader& header) {
    Status policy = header.validate(registry_, requiredAlgorithm_);
    if (!policy.ok()) {
        lastStatus_ = policy;
        return policy;
    }

    piAccepted_ = true;
    pi_ = header;

    if (anchored_) {
        if (header.mi != lastMi_) {
            Status mismatch = Status::failure(
                Error::PiMiMismatch,
                "PI MI does not match the LFSR-synchronized MI");
            lastStatus_ = mismatch;
            return mismatch;
        }
    } else {
        pendingPiMi_ = true;
        pendingPiMiValue_ = header.mi;
    }
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status DmrSyncReceiver::ingestEmbRaw(const uint8_t* bytes, size_t length,
                                     uint32_t* recoveredMi, bool* acquired) {
    EmbFragment fragment;
    Status status = EmbFragment::parse(bytes, length, fragment);
    if (!status.ok()) {
        lastStatus_ = status;
        return status;
    }
    return ingestFragment(fragment, recoveredMi, acquired);
}

Status DmrSyncReceiver::ingestFragment(const EmbFragment& fragment,
                                       uint32_t* recoveredMi,
                                       bool* acquired) {
    uint32_t mi = 0;
    bool complete = false;
    Status status = reassembler_.feed(fragment, mi, complete);
    if (!status.ok()) {
        lastStatus_ = status;
        return status;
    }
    if (!complete) {
        lastStatus_ = Status::success();
        return lastStatus_;
    }

    bool didAcquire = false;
    status = handleCandidate(fragment.superframeSeq, mi, didAcquire);
    lastStatus_ = status;
    if (recoveredMi != nullptr) {
        *recoveredMi = mi;
    }
    if (acquired != nullptr) {
        *acquired = didAcquire;
    }
    return status;
}

Status DmrSyncReceiver::handleCandidate(uint32_t seq, uint32_t mi,
                                        bool& acquired) {
    acquired = false;

    if (!anchored_) {
        // Late Entry: a consecutive EMB/LC shard set recovered the current MI.
        if (pendingPiMi_ && pendingPiMiValue_ != mi) {
            return Status::failure(Error::PiMiMismatch,
                                   "reassembled MI disagrees with PI MI");
        }
        anchored_ = true;
        acquired_ = true;
        acquired = true;
        lastSeq_ = seq;
        lastMi_ = mi;
        seenMi_.insert(mi);
        pendingPiMi_ = false;
        return Status::success();
    }

    if (seq == lastSeq_) {
        if (mi == lastMi_) {
            return Status::failure(Error::MiReplay,
                                   "duplicate superframe MI/sequence");
        }
        return Status::failure(Error::Tampered,
                               "conflicting MI for the same superframe");
    }

    if (seq < lastSeq_) {
        return Status::failure(Error::MiReplay,
                               "superframe sequence number went backwards");
    }

    const uint32_t gap = seq - lastSeq_;
    const uint32_t expected = MiLfsr::advanceN(lastMi_, gap);

    if (mi == lastMi_) {
        return Status::failure(Error::MiStall,
                               "MI stalled across a superframe boundary");
    }

    if (mi == expected) {
        if (pendingPiMi_ && pendingPiMiValue_ != mi) {
            return Status::failure(Error::PiMiMismatch,
                                   "reassembled MI disagrees with PI MI");
        }
        lastSeq_ = seq;
        lastMi_ = mi;
        seenMi_.insert(mi);
        pendingPiMi_ = false;
        return Status::success();
    }

    if (seenMi_.find(mi) != seenMi_.end()) {
        return Status::failure(Error::MiReplay,
                               "MI value reused from an earlier superframe");
    }

    return Status::failure(Error::MiEvolution,
                          "MI does not follow x^32+x^22+x^2+x+1 evolution");
}

Status DmrSyncReceiver::decryptVoice(uint32_t mi, const uint8_t* cipher,
                                     size_t length, Bytes& plain) const {
    if (!piAccepted_) {
        return Status::failure(Error::NotSynchronized,
                               "no accepted PI Header / key binding");
    }
    const Bytes* key = registry_.find(pi_.keyId);
    if (key == nullptr) {
        return Status::failure(Error::UnknownKeyId,
                               "PI Key ID is not registered");
    }
    if (key->size() != AES256_KEY_BYTES) {
        return Status::failure(Error::BadKeyLength,
                               "registered key is not 32 bytes");
    }

    uint8_t iv[AES_BLOCK_BYTES];
    miToIv(mi, iv);
    Aes256Ofb engine(key->data(), iv);
    plain.assign(cipher, cipher + length);
    engine.apply(plain.data(), plain.size());
    return Status::success();
}

Status DmrSyncReceiver::decryptLatest(const Bytes& cipher, Bytes& plain) const {
    if (!anchored_) {
        return Status::failure(Error::NotSynchronized,
                               "MI chain not synchronized");
    }
    return decryptVoice(lastMi_, cipher.data(), cipher.size(), plain);
}

} // namespace dmrpsync
