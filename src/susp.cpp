#include "common.hpp"
#include "susp.hpp"

#include <algorithm>
#include <cstdio>
#include <set>
#include <unordered_set>

namespace isorr {

namespace {
uint16_t readSig(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

bool validNm(const std::string& s) {
    for (char c : s) {
        if (c == '/' || c == '\0') return false;
    }
    return true;
}
}  // namespace

SuspParser::SuspParser(const BlockDevice& device, uint32_t volumeBlocks)
    : device_(device), volumeBlocks_(volumeBlocks) {}

bool SuspParser::parseRecord(const uint8_t* record, uint8_t recordLen,
                             SuspData& out, std::string& err) const {
    out = SuspData();
    if (recordLen < 34) {
        err = "directory record shorter than 34 bytes";
        return false;
    }
    uint8_t fileIdLen = record[32];
    uint8_t areaOff = suspAreaOffset(fileIdLen);
    if (areaOff > recordLen) {
        err = "SUSP area offset past end of record";
        return false;
    }
    bool nmOpen = false;
    bool slOpen = false;
    std::vector<CeRef> chain;
    if (!parseArea(record + areaOff, static_cast<uint32_t>(recordLen) - areaOff,
                   true, out, nmOpen, slOpen, err)) {
        return false;
    }
    if (out.hasSl) out.slTarget = buildSlTarget(out.slComponents);
    if (out.hasNm && !validNm(out.nm)) {
        err = "NM name contains '/' or NUL";
        return false;
    }
    return true;
}

bool SuspParser::parseArea(const uint8_t* area, uint32_t areaLen, bool allowCe,
                           SuspData& out, bool& nmOpen, bool& slOpen,
                           std::string& err) const {
    uint32_t pos = 0;
    while (pos + 4u <= areaLen) {
        uint16_t signature = readSig(area + pos);
        uint8_t entryLen = area[pos + 2];
        uint8_t entryVer = area[pos + 3];
        (void)entryVer;
        if (entryLen < 4) {
            err = "SUSP entry length below 4";
            return false;
        }
        if (pos + entryLen > areaLen) {
            err = "SUSP entry overruns its area";
            return false;
        }
        if (signature == kSigST) {
            return true;  // Continuation bytes follow but must be ignored.
        }
        CeRef ce;
        bool sawCe = false;
        const uint8_t* body = area + pos + 4;
        uint8_t bodyLen = static_cast<uint8_t>(entryLen - 4u);
        if (!handleEntry(signature, entryLen, body, bodyLen, out, nmOpen,
                         slOpen, ce, sawCe, err)) {
            return false;
        }
        if (sawCe) {
            if (!allowCe) {
                err = "CE entry inside continuation area";
                return false;
            }
            std::vector<CeRef> chain;
            if (!followCe(ce, out, nmOpen, slOpen, chain, err)) return false;
            return true;
        }
        pos += entryLen;
    }
    return true;
}

bool SuspParser::handleEntry(uint16_t signature, uint8_t entryLen,
                             const uint8_t* body, uint8_t bodyLen,
                             SuspData& out, bool& nmOpen, bool& slOpen,
                             CeRef& ce, bool& sawCe, std::string& err) const {
    switch (signature) {
        case kSigSP: {
            if (entryLen != 7) {
                err = "SP entry has invalid length";
                return false;
            }
            if (body[0] != 0xBE || body[1] != 0xEF) {
                err = "SP check bytes invalid";
                return false;
            }
            out.spSeen = true;
            out.lenSkp = body[2];
            ++stats_.suspSpSeen;
            return true;
        }
        case kSigCE: {
            if (entryLen != 28) {
                err = "CE entry has invalid length";
                return false;
            }
            uint32_t lba = 0;
            uint32_t offset = 0;
            uint32_t length = 0;
            if (!rd32both(body, lba) || !rd32both(body + 8, offset) ||
                !rd32both(body + 16, length)) {
                err = "CE both-byte-order fields disagree";
                return false;
            }
            ce = CeRef{lba, offset, length};
            sawCe = true;
            return true;
        }
        case kSigPX: {
            if (entryLen != 36 && entryLen != 44) {
                err = "PX entry has invalid length";
                return false;
            }
            uint32_t links = 0;
            if (!rd32both(body, out.mode) || !rd32both(body + 8, out.uid) ||
                !rd32both(body + 16, out.gid) || !rd32both(body + 24, links)) {
                err = "PX both-byte-order fields disagree";
                return false;
            }
            out.nlink = links;
            out.hasPx = true;
            return true;
        }
        case kSigNM: {
            if (entryLen < 5) {
                err = "NM entry has invalid length";
                return false;
            }
            uint8_t flags = body[0];
            bool cont = (flags & kSuspContinue) != 0;
            if (flags & (kSuspCurrent | kSuspParent | kSuspRoot)) {
                if (bodyLen != 1) {
                    err = "special NM component carries data";
                    return false;
                }
                if (flags & kSuspCurrent) out.nm += ".";
                if (flags & kSuspParent) out.nm += "..";
            } else {
                std::string part(reinterpret_cast<const char*>(body + 1),
                                 static_cast<size_t>(bodyLen) - 1u);
                if (!validNm(part)) {
                    err = "NM component contains '/' or NUL";
                    return false;
                }
                // A fresh NM (nmOpen false, no prior NM) is an error if one
                // already completed. But a continuation arriving after a CE
                // boundary is allowed while nmOpen is still set.
                if (!nmOpen && out.hasNm && !cont) {
                    err = "duplicate non-continued NM entries";
                    return false;
                }
                out.nm += part;
            }
            out.hasNm = true;
            nmOpen = cont;
            return true;
        }
        case kSigSL: {
            if (entryLen < 5) {
                err = "SL entry has invalid length";
                return false;
            }
            uint8_t flags = body[0];
            bool cont = (flags & kSuspContinue) != 0;
            if (!slOpen && out.hasSl && !out.slComponents.empty()) {
                err = "duplicate non-continued SL entries";
                return false;
            }
            uint32_t p = 1;
            while (p < bodyLen) {
                if (p + 2u > bodyLen) {
                    err = "truncated SL component header";
                    return false;
                }
                uint8_t cflags = body[p];
                uint8_t clen = body[p + 1];
                if (p + 2u + clen > bodyLen) {
                    err = "SL component overruns entry";
                    return false;
                }
                SlComponent comp;
                comp.flags = cflags;
                if (cflags & (kSuspCurrent | kSuspParent | kSuspRoot)) {
                    if (clen != 0) {
                        err = "special SL component carries data";
                        return false;
                    }
                } else {
                    comp.name.assign(reinterpret_cast<const char*>(body + p + 2),
                                     clen);
                    if (!validNm(comp.name)) {
                        err = "SL component contains '/' or NUL";
                        return false;
                    }
                }
                out.slComponents.push_back(std::move(comp));
                p = static_cast<uint32_t>(p + 2u + clen);
            }
            out.hasSl = true;
            slOpen = cont;
            return true;
        }
        case kSigCL: {
            if (entryLen != 12) {
                err = "CL entry has invalid length";
                return false;
            }
            if (!rd32both(body, out.clLba)) {
                err = "CL both-byte-order fields disagree";
                return false;
            }
            out.hasCl = true;
            return true;
        }
        case kSigPL: {
            if (entryLen != 12) {
                err = "PL entry has invalid length";
                return false;
            }
            if (!rd32both(body, out.plLba)) {
                err = "PL both-byte-order fields disagree";
                return false;
            }
            out.hasPl = true;
            return true;
        }
        case kSigRE: {
            if (entryLen != 4) {
                err = "RE entry has invalid length";
                return false;
            }
            out.hasRe = true;
            return true;
        }
        case kSigER:
        case kSigES:
        case kSigTF:
            return true;  // Recognized; no Rock Ridge semantics needed here.
        default:
            return true;  // Skip unknown SUSP entries per spec.
    }
}

bool SuspParser::followCe(const CeRef& first, SuspData& out, bool& nmOpen,
                          bool& slOpen, std::vector<CeRef>& chain,
                          std::string& err) const {
    CeRef current = first;
    std::unordered_set<uint64_t> visited;
    while (true) {
        if (chain.size() >= kMaxCeDepth) {
            err = "CE continuation chain too deep";
            return false;
        }
        uint64_t key = (static_cast<uint64_t>(current.lba) << 32)
                     | current.offset;
        if (visited.count(key) != 0) {
            err = "CE continuation chain contains a loop";
            return false;
        }
        visited.insert(key);
        chain.push_back(current);

        if (current.length == 0) {
            err = "CE area has zero length";
            return false;
        }
        if (current.offset >= kBlockSize ||
            (current.offset & 1u) != 0) {
            err = "CE area offset invalid";
            return false;
        }
        uint64_t span = static_cast<uint64_t>(current.offset) + current.length;
        uint32_t need = alignBlocks(span);
        uint64_t endLba = static_cast<uint64_t>(current.lba) + need;
        if (endLba > volumeBlocks_) {
            err = "CE continuation area out of volume bounds";
            return false;
        }
        std::vector<uint8_t> buf(static_cast<size_t>(need) * kBlockSize);
        if (!device_.readBlocks(current.lba, need, buf.data())) {
            err = "CE area read failed";
            return false;
        }
        ++stats_.ceEntriesFollowed;
        stats_.maxCeChainDepth = std::max(
            stats_.maxCeChainDepth,
            static_cast<uint32_t>(chain.size()));

        bool nextNmOpen = nmOpen;
        bool nextSlOpen = slOpen;
        CeRef next{};
        bool hasNext = false;

        // parseArea's direct CE handling is disabled so the chain loop stays
        // in this function and can enforce global loop detection.
        uint32_t pos = current.offset;
        uint32_t end = current.offset + current.length;
        while (pos + 4u <= end) {
            const uint8_t* area = buf.data();
            uint16_t signature = readSig(area + pos);
            uint8_t entryLen = area[pos + 2];
            if (entryLen < 4 || pos + entryLen > end) {
                err = "malformed SUSP entry in continuation area";
                return false;
            }
            if (signature == kSigST) break;
            CeRef dummy;
            bool sawCe = false;
            if (!handleEntry(signature, entryLen, area + pos + 4,
                             static_cast<uint8_t>(entryLen - 4u), out,
                             nextNmOpen, nextSlOpen, dummy, sawCe, err)) {
                return false;
            }
            if (sawCe) {
                next = dummy;
                hasNext = true;
                pos = static_cast<uint32_t>(pos + entryLen);
                break;
            }
            pos = static_cast<uint32_t>(pos + entryLen);
        }
        nmOpen = nextNmOpen;
        slOpen = nextSlOpen;
        if (!hasNext) return true;
        current = next;
    }
}

std::string buildSlTarget(const std::vector<SlComponent>& components) {
    std::string target;
    bool first = true;
    for (const SlComponent& c : components) {
        if (c.flags & kSuspRoot) {
            target = "/";
            first = true;
            continue;
        }
        if (c.flags & kSuspCurrent) {
            if (!first) target += "/";
            target += ".";
            first = false;
            continue;
        }
        if (c.flags & kSuspParent) {
            if (!first) target += "/";
            target += "..";
            first = false;
            continue;
        }
        if (!first) target += "/";
        target += c.name;
        first = false;
    }
    return target;
}

}  // namespace isorr
