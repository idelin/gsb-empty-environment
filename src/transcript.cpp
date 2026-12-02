#include "spdmv/transcript.hpp"

#include <cstring>

#include "spdmv/sha2.hpp"

namespace spdmv {

const char* defaultTh1Label() {
    return "DSP0274-V1.2-KEY-EXCHANGE-TH1";
}

const char* defaultTh2Label() {
    return "DSP0274-V1.2-FINISH-TH2";
}

Status makeThContextPrefix(HashAlgo algo, uint8_t spdmVersion, uint8_t stage,
                           const std::string& label, Bytes& out) {
    if (stage != TH_STAGE_1 && stage != TH_STAGE_2) {
        return Status::failure(Error::Internal, "invalid TH stage tag");
    }
    constexpr size_t labelCapacity = TH_CONTEXT_PREFIX_SIZE - 8;  // 56
    if (label.size() > labelCapacity) {
        return Status::failure(Error::ContextTooLong,
                               "TH context label exceeds 56 bytes");
    }
    out.assign(TH_CONTEXT_PREFIX_SIZE, 0);
    out[0] = 'S';
    out[1] = 'P';
    out[2] = 'D';
    out[3] = 'M';
    out[4] = TH_CONTEXT_FRAME_VERSION;
    out[5] = spdmVersion;
    out[6] = stage;
    out[7] = static_cast<uint8_t>(algo == HashAlgo::Sha256 ? 0 : 1);
    if (!label.empty()) {
        std::memcpy(out.data() + 8, label.data(), label.size());
    }
    // Remaining label bytes stay zero: deterministic NUL padding rule.
    return Status::success();
}

Transcript::Transcript() : api_(&builtinHashApi()), algo_(HashAlgo::Sha256) {}

Transcript::Transcript(const HashApi& api, HashAlgo algo)
    : api_(&api), algo_(algo) {}

void Transcript::setHashApi(const HashApi& api, HashAlgo algo) {
    api_ = &api;
    algo_ = algo;
}

void Transcript::append(TranscriptStream stream, const uint8_t* data,
                        size_t length) {
    if (length == 0) {
        return;
    }
    chunks_[stream].emplace_back(data, data + length);
}

void Transcript::append(TranscriptStream stream, const Bytes& data) {
    append(stream, data.data(), data.size());
}

size_t Transcript::chunkCount(TranscriptStream stream) const {
    auto it = chunks_.find(stream);
    return it == chunks_.end() ? 0 : it->second.size();
}

size_t Transcript::byteSize(TranscriptStream stream) const {
    auto it = chunks_.find(stream);
    if (it == chunks_.end()) {
        return 0;
    }
    size_t total = 0;
    for (const Bytes& chunk : it->second) {
        total += chunk.size();
    }
    return total;
}

void Transcript::clear() {
    chunks_.clear();
}

Bytes Transcript::digest(TranscriptStream stream) const {
    IncrementalHash hasher(*api_, algo_);
    auto it = chunks_.find(stream);
    if (it != chunks_.end()) {
        for (const Bytes& chunk : it->second) {
            hasher.update(chunk);
        }
    }
    return hasher.finalize();
}

Bytes Transcript::digestWithPrefix(TranscriptStream stream,
                                   const uint8_t* prefix,
                                   size_t prefixLength) const {
    IncrementalHash hasher(*api_, algo_);
    if (prefix != nullptr && prefixLength > 0) {
        hasher.update(prefix, prefixLength);
    }
    auto it = chunks_.find(stream);
    if (it != chunks_.end()) {
        for (const Bytes& chunk : it->second) {
            hasher.update(chunk);
        }
    }
    return hasher.finalize();
}

Status Transcript::thDigest(uint8_t spdmVersion, uint8_t stage, Bytes& out,
                           const std::string& label) const {
    std::string effectiveLabel = label;
    if (effectiveLabel.empty()) {
        effectiveLabel = (stage == TH_STAGE_1) ? defaultTh1Label()
                                               : defaultTh2Label();
    }
    Bytes prefix;
    Status st = makeThContextPrefix(algo_, spdmVersion, stage,
                                   effectiveLabel, prefix);
    if (!st.ok()) {
        return st;
    }
    out = digestWithPrefix(stage == TH_STAGE_1 ? TranscriptStream::Th1
                                               : TranscriptStream::Th2,
                           prefix.data(), prefix.size());
    return Status::success();
}

}  // namespace spdmv
