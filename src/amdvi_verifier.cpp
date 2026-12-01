#include "amdvi/amdvi.hpp"
#include "amdvi/amdvi_layout.hpp"
#include "amdvi/amdvi_util.hpp"

#include <algorithm>
#include <cstring>
#include <set>
#include <unordered_set>

namespace amdvi {

const char* errorName(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::DteNotPresent: return "DteNotPresent";
    case ErrorCode::DteReservedBitSet: return "DteReservedBitSet";
    case ErrorCode::DteInvalidMode: return "DteInvalidMode";
    case ErrorCode::DteInvalidFlagCombination:
        return "DteInvalidFlagCombination";
    case ErrorCode::DteRootNotAligned: return "DteRootNotAligned";
    case ErrorCode::DteRootOutOfRange: return "DteRootOutOfRange";
    case ErrorCode::DteIrtNotAligned: return "DteIrtNotAligned";
    case ErrorCode::DteIrtOutOfRange: return "DteIrtOutOfRange";
    case ErrorCode::DteGuestVirtualizationBlocked:
        return "DteGuestVirtualizationBlocked";
    case ErrorCode::DteInterruptPassthrough: return "DteInterruptPassthrough";
    case ErrorCode::DteInterruptRemapDisabled:
        return "DteInterruptRemapDisabled";
    case ErrorCode::DteDomainNotAllowed: return "DteDomainNotAllowed";
    case ErrorCode::DteDomainAliasConflict: return "DteDomainAliasConflict";
    case ErrorCode::TableReadFault: return "TableReadFault";
    case ErrorCode::PteReadFault: return "PteReadFault";
    case ErrorCode::PteReservedBitSet: return "PteReservedBitSet";
    case ErrorCode::PteInvalidNextLevel: return "PteInvalidNextLevel";
    case ErrorCode::PteTablePointerNotAligned:
        return "PteTablePointerNotAligned";
    case ErrorCode::PtePointerOutOfRange: return "PtePointerOutOfRange";
    case ErrorCode::PteSelfLoop: return "PteSelfLoop";
    case ErrorCode::PteCrossLevelAlias: return "PteCrossLevelAlias";
    case ErrorCode::PteInvalidLargePage: return "PteInvalidLargePage";
    case ErrorCode::PteLargePageAlignment: return "PteLargePageAlignment";
    case ErrorCode::DmaRangeOverflow: return "DmaRangeOverflow";
    case ErrorCode::DmaOwnerViolation: return "DmaOwnerViolation";
    case ErrorCode::DmaWriteProhibited: return "DmaWriteProhibited";
    case ErrorCode::DmaNoPermission: return "DmaNoPermission";
    case ErrorCode::WalkLimitExceeded: return "WalkLimitExceeded";
    case ErrorCode::IrteReadFault: return "IrteReadFault";
    case ErrorCode::IrteReservedBitSet: return "IrteReservedBitSet";
    case ErrorCode::IrteRemapDisabled: return "IrteRemapDisabled";
    case ErrorCode::IrteInvalidIntType: return "IrteInvalidIntType";
    case ErrorCode::IrtePassThroughFlag: return "IrtePassThroughFlag";
    case ErrorCode::IrteSysMgtFlag: return "IrteSysMgtFlag";
    case ErrorCode::IrteDestinationViolation:
        return "IrteDestinationViolation";
    case ErrorCode::IrteVectorViolation: return "IrteVectorViolation";
    case ErrorCode::IrteGuestPointerNotAligned:
        return "IrteGuestPointerNotAligned";
    case ErrorCode::IrteGuestPointerOutOfRange:
        return "IrteGuestPointerOutOfRange";
    case ErrorCode::IrteGuestOwnerViolation:
        return "IrteGuestOwnerViolation";
    case ErrorCode::InvalidParameter: return "InvalidParameter";
    }
    return "Unknown";
}

FlatMemoryImage::FlatMemoryImage(std::vector<Block> blocks)
    : blocks_(std::move(blocks)) {}

void FlatMemoryImage::addBlock(uint64_t address,
                               std::vector<uint8_t> bytes) {
    blocks_.push_back(Block{address, std::move(bytes)});
}

bool FlatMemoryImage::read(uint64_t address, void* dst,
                           std::size_t size) const {
    if (size == 0) {
        return true;
    }
    const uint64_t last = address + static_cast<uint64_t>(size) - 1u;
    if (last < address) {
        return false;
    }
    for (const Block& block : blocks_) {
        const uint64_t blockLast =
            block.address + static_cast<uint64_t>(block.bytes.size()) - 1u;
        if (address >= block.address && last <= blockLast) {
            const std::size_t offset =
                static_cast<std::size_t>(address - block.address);
            std::memcpy(dst, block.bytes.data() + offset, size);
            return true;
        }
    }
    return false;
}

std::vector<PhysicalRange> bitmapToRanges(const BitmapView& bitmap) {
    std::vector<PhysicalRange> result;
    if (bitmap.data == nullptr || bitmap.byteLength == 0 ||
        bitmap.pageShift < 12u) {
        return result;
    }
    const uint64_t pageSize = uint64_t{1} << bitmap.pageShift;
    const std::size_t totalBits = bitmap.byteLength * 8u;
    uint64_t runStartFrame = 0;
    bool inRun = false;
    for (std::size_t index = 0; index < totalBits; ++index) {
        const bool owned =
            (bitmap.data[index / 8u] &
             static_cast<uint8_t>(1u << (index % 8u))) != 0;
        if (owned && !inRun) {
            runStartFrame = static_cast<uint64_t>(index);
            inRun = true;
        } else if (!owned && inRun) {
            result.push_back(PhysicalRange{
                bitmap.baseAddress + runStartFrame * pageSize,
                bitmap.baseAddress +
                    static_cast<uint64_t>(index) * pageSize - 1u,
                true, true});
            inRun = false;
        }
    }
    if (inRun) {
        result.push_back(PhysicalRange{
            bitmap.baseAddress + runStartFrame * pageSize,
            bitmap.baseAddress +
                static_cast<uint64_t>(totalBits) * pageSize - 1u,
            true, true});
    }
    return detail::mergeRanges(std::move(result));
}

bool VerificationReport::ok() const {
    return allDiagnostics().empty();
}

const std::vector<Diagnostic>& VerificationReport::allDiagnostics() const {
    if (cachedDiagnostics_.empty() && !devices.empty()) {
        for (const DeviceReport& device : devices) {
            cachedDiagnostics_.insert(cachedDiagnostics_.end(),
                                      device.diagnostics.begin(),
                                      device.diagnostics.end());
        }
    }
    return cachedDiagnostics_;
}

} // namespace amdvi
