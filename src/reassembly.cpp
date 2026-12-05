#include "wmbus/reassembly.hpp"

#include "wmbus/frame.hpp"

#include <algorithm>

namespace wmbus {

std::string FragmentIdentity::key() const {
    Bytes raw;
    raw.reserve(10);
    raw.insert(raw.end(), m.begin(), m.end());
    raw.insert(raw.end(), a.begin(), a.end());
    raw.push_back(keyId);
    raw.push_back(keyVersion);
    return std::string(reinterpret_cast<const char*>(raw.data()), raw.size());
}

bool FragmentIdentity::operator<(const FragmentIdentity& other) const {
    return key() < other.key();
}

FragmentReassembler::FragmentReassembler(ReassemblyLimits limits)
    : limits_(limits) {}

void FragmentReassembler::resetIdentity(const FragmentIdentity& identity) {
    groups_.erase(identity.key());
}

void FragmentReassembler::resetAll() {
    groups_.clear();
}

Result<ReassemblyOutput> FragmentReassembler::submit(
    const FragmentInput& fragment) {
    if (fragment.chunk.empty()) {
        return Err::FragmentMalformed;
    }
    if ((fragment.fid & kFclFidMask) != fragment.fid) {
        return Err::FragmentStateError;
    }

    const std::string groupKey = fragment.identity.key();
    auto found = groups_.find(groupKey);

    if (found == groups_.end() || !found->second.active) {
        // No open group: a new message must start at fragment sequence 0.
        if (fragment.fid != 0) {
            return Err::FragmentStateError;
        }
        if (!fragment.moreFragments) {
            // Single-frame (unfragmented) message.
            ReassemblyOutput output;
            output.complete = true;
            output.message = fragment.chunk;
            return Result<ReassemblyOutput>(std::move(output));
        }

        if (fragment.chunk.size() > limits_.maxTotalBytes ||
            limits_.maxFragments == 0) {
            return Err::FragmentTooLarge;
        }

        Group group;
        group.identity = fragment.identity;
        group.active = true;
        group.nextFid = 1;
        group.chunks.push_back(fragment.chunk);
        group.intervals.emplace_back(0, fragment.chunk.size());
        group.totalBytes = fragment.chunk.size();
        group.fragmentCount = 1;
        groups_.emplace(groupKey, std::move(group));

        ReassemblyOutput output;
        output.complete = false;
        return Result<ReassemblyOutput>(std::move(output));
    }

    Group& group = found->second;

    // Identity/key-version consistency is guaranteed by the group key, but
    // re-check explicitly for defense in depth.
    if (group.identity.m != fragment.identity.m ||
        group.identity.a != fragment.identity.a) {
        return Err::FragmentIdentityMismatch;
    }
    if (group.identity.keyId != fragment.identity.keyId ||
        group.identity.keyVersion != fragment.identity.keyVersion) {
        return Err::FragmentKeyVersionMismatch;
    }

    if (fragment.fid < group.nextFid) {
        // A slot already filled: duplicate retransmission or offset overlap.
        return Err::FragmentOverlap;
    }
    if (fragment.fid > group.nextFid) {
        return Err::FragmentSequenceGap;
    }

    const std::size_t offset = group.totalBytes;
    const std::size_t end = offset + fragment.chunk.size();

    for (const auto& interval : group.intervals) {
        const std::size_t existingStart = interval.first;
        const std::size_t existingEnd = interval.second;
        if (offset < existingEnd && existingStart < end) {
            return Err::FragmentOverlap;
        }
    }

    if (group.fragmentCount + 1 > limits_.maxFragments) {
        return Err::FragmentTooLarge;
    }
    if (end > limits_.maxTotalBytes) {
        return Err::FragmentTooLarge;
    }

    // All checks passed: mutate the authenticated cache.
    group.chunks.push_back(fragment.chunk);
    group.intervals.emplace_back(offset, end);
    group.totalBytes = end;
    ++group.fragmentCount;
    group.nextFid = static_cast<std::uint16_t>(group.nextFid + 1);

    if (!fragment.moreFragments) {
        Bytes assembled;
        assembled.reserve(group.totalBytes);
        for (const Bytes& chunk : group.chunks) {
            appendBytes(assembled, chunk);
        }
        groups_.erase(found);
        ReassemblyOutput output;
        output.complete = true;
        output.message = std::move(assembled);
        return Result<ReassemblyOutput>(std::move(output));
    }

    ReassemblyOutput output;
    output.complete = false;
    return Result<ReassemblyOutput>(std::move(output));
}

} // namespace wmbus
