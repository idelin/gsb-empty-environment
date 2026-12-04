#include "bitlocker/bitlocker.hpp"

#include "internal.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <vector>

namespace bitlocker {

namespace {

struct Candidate {
    ReplicaReport report;
    MetadataHeader header{};
    DatumTree tree;
    bool has_header = false;
};

bool isTailValidation(const Datum& datum) {
    return datum.entry_type == static_cast<std::uint16_t>(EntryType::TailValidation) ||
           datum.entry_type == static_cast<std::uint16_t>(EntryType::Validation);
}

Status inspectReplicaAt(const BitlockerMetadata& engine,
                        ByteView media,
                        std::uint64_t offset,
                        std::size_t index,
                        Candidate& candidate) {
    ReplicaReport& report = candidate.report;
    report.index = index;
    report.offset = offset;

    if (!detail::rangeFits(static_cast<std::size_t>(offset),
                           kMetadataHeaderSize, media.size)) {
        report.status = Status::MediaTooShort;
        report.message = "metadata offset is outside the media";
        return report.status;
    }

    const ByteView replica_view(media.data + static_cast<std::size_t>(offset),
                               media.size - static_cast<std::size_t>(offset));
    std::string message;
    Status status = engine.parseMetadataHeader(replica_view, candidate.header, &message);
    candidate.has_header = (status == Status::Ok);
    if (status != Status::Ok) {
        report.status = status;
        report.message = message;
        return status;
    }
    report.generation = candidate.header.generation;

    if (!detail::rangeFits(static_cast<std::size_t>(offset),
                           candidate.header.size, media.size)) {
        report.status = Status::LayoutOverflow;
        report.message = "metadata Size extends outside the media";
        return report.status;
    }

    const std::size_t datum_offset =
        static_cast<std::size_t>(offset) + candidate.header.header_size;
    const std::size_t datum_size =
        candidate.header.size - candidate.header.header_size;
    if (!detail::rangeFits(datum_offset, datum_size, media.size)) {
        report.status = Status::LayoutOverflow;
        report.message = "Datum region extends outside the metadata copy";
        return report.status;
    }

    const ByteView datum_region(media.data + datum_offset, datum_size);
    status = engine.parseDatumTree(datum_region, candidate.tree, {}, &message);
    if (status != Status::Ok) {
        report.status = status;
        report.message = message;
        return status;
    }

    if (candidate.tree.entries.empty()) {
        report.status = Status::ValidationBlockMissing;
        report.message = "metadata copy has no Datum entries";
        return report.status;
    }

    const Datum& tail = candidate.tree.entries.back();
    if (!isTailValidation(tail)) {
        report.status = Status::ValidationBlockMissing;
        report.message = "last top-level Datum is not a VALIDATION block";
        return report.status;
    }
    if (tail.value.size() != kValidationDigestSize) {
        report.status = Status::MalformedDatumValue;
        report.message = "VALIDATION digest must be exactly 32 bytes";
        return report.status;
    }

    const std::size_t prefix_length =
        candidate.header.header_size + tail.header_offset_in_copy;
    if (!detail::rangeFits(static_cast<std::size_t>(offset), prefix_length, media.size)) {
        report.status = Status::LayoutOverflow;
        report.message = "validation prefix range is invalid";
        return report.status;
    }

    const ByteView prefix(media.data + static_cast<std::size_t>(offset), prefix_length);
    std::array<std::uint8_t, kSha256Size> computed_digest{};
    if (!detail::sha256(engine.crypto(), prefix, computed_digest, &message)) {
        report.status = Status::CryptoCallbackMissing;
        report.message = message;
        return report.status;
    }
    report.validation_digest = computed_digest;

    if (!constantTimeEqual(tail.value.data(), computed_digest.data(),
                          kValidationDigestSize)) {
        report.status = Status::ValidationDigestMismatch;
        report.message = "tail VALIDATION SHA-256 digest does not match";
        return report.status;
    }
    report.validation_valid = true;

    const ByteView content(media.data + static_cast<std::size_t>(offset),
                           candidate.header.size);
    if (!detail::sha256(engine.crypto(), content, report.content_digest, &message)) {
        report.status = Status::CryptoCallbackMissing;
        report.message = message;
        return report.status;
    }

    report.structurally_valid = true;
    report.status = Status::Ok;
    report.message = "replica verified";
    return Status::Ok;
}

Status validateDeclaredLayout(const BitlockerMetadata& engine,
                              ByteView media,
                              const FveInfoHeader& info,
                              const std::array<Candidate, 3>& candidates) {
    std::array<MetadataHeader, 3> headers{};
    bool complete = true;
    for (std::size_t i = 0; i < 3; ++i) {
        if (candidates[i].has_header) {
            headers[i] = candidates[i].header;
        } else {
            complete = false;
        }
    }

    if (complete) {
        return engine.validateLayout(media, info, headers);
    }

    // If a header itself cannot be decoded, its offset still must point into
    // the medium. Pairwise overlap cannot be proven for that damaged copy;
    // the per-replica path excludes it unless all consensus candidates fail.
    for (std::size_t i = 0; i < 3; ++i) {
        const std::uint64_t offset = info.metadata_offsets[i];
        if (offset >= media.size || media.size - offset < kMetadataHeaderSize) {
            return Status::LayoutOverflow;
        }
    }
    return Status::Ok;
}

}  // namespace

Status BitlockerMetadata::resolveConsensus(ByteView media,
                                           WatermarkStore* watermark,
                                           ConsensusResult& result,
                                           std::string* error) const {
    result = ConsensusResult{};

    FveInfoHeader info;
    Status status = parseInfoHeader(media, info, error);
    if (status != Status::Ok) {
        return status;
    }
    result.info = info;

    if (!crypto_.sha256) {
        return detail::fail(Status::CryptoCallbackMissing, error,
                            "SHA-256 host callback is required for consensus");
    }

    std::array<Candidate, 3> candidates{};
    for (std::size_t i = 0; i < 3; ++i) {
        inspectReplicaAt(*this, media, info.metadata_offsets[i], i, candidates[i]);
        result.replicas.push_back(candidates[i].report);
    }

    status = validateDeclaredLayout(*this, media, info,
                                   candidates);
    if (status != Status::Ok) {
        return detail::fail(status, error,
                            status == Status::CopyOverlap
                                ? "metadata replica layout overlaps"
                                : "metadata replica layout is outside the media");
    }

    std::vector<std::size_t> valid;
    std::uint32_t highest_generation = 0;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const Candidate& candidate = candidates[i];
        if (candidate.report.structurally_valid && candidate.report.validation_valid) {
            valid.push_back(i);
            highest_generation =
                std::max(highest_generation, candidate.header.generation);
        }
    }

    if (valid.empty()) {
        return detail::fail(Status::NoValidReplica, error,
                            "none of the three metadata replicas passed validation");
    }

    std::vector<std::size_t> current_generation;
    for (std::size_t index : valid) {
        if (candidates[index].header.generation == highest_generation) {
            current_generation.push_back(index);
        }
    }

    const std::array<std::uint8_t, kSha256Size>& reference_digest =
        candidates[current_generation.front()].report.content_digest;
    for (std::size_t index : current_generation) {
        if (!constantTimeEqual(reference_digest.data(),
                               candidates[index].report.content_digest.data(),
                               kSha256Size)) {
            return detail::fail(Status::GenerationConflict, error,
                                "valid replicas at the same generation disagree");
        }
    }

    if (watermark != nullptr) {
        std::uint64_t persisted_generation = 0;
        if (!watermark->loadGeneration(persisted_generation)) {
            return detail::fail(Status::WatermarkError, error,
                                "persistent generation watermark could not be read");
        }
        if (static_cast<std::uint64_t>(highest_generation) < persisted_generation) {
            return detail::fail(Status::GenerationRollback, error,
                                "selected metadata generation is below the watermark");
        }
    }

    const std::size_t selected = current_generation.front();
    const Candidate& winner = candidates[selected];
    result.metadata = winner.header;
    result.tree = winner.tree;
    result.selected_index = selected;
    result.generation = winner.header.generation;
    result.content_digest = winner.report.content_digest;
    result.replica = ByteView(media.data + static_cast<std::size_t>(info.metadata_offsets[selected]),
                              winner.header.size);

    for (std::size_t i = 0; i < result.replicas.size(); ++i) {
        result.replicas[i] = candidates[i].report;
    }

    if (error != nullptr) {
        *error = "consensus selected replica " + std::to_string(selected) +
                 " at generation " + std::to_string(highest_generation);
    }
    return Status::Ok;
}

}  // namespace bitlocker
