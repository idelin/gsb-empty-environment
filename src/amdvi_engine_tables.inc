struct WalkState {
    std::unordered_set<uint64_t> visitedTables;
    std::vector<PathEntry> path;
    unsigned pteVisits = 0;
    bool limitReached = false;
};

Diagnostic makeDiag(DeviceReport& report, ErrorCode code,
                    std::string message) {
    Diagnostic diag;
    diag.code = code;
    diag.deviceId = report.deviceId;
    diag.domainId = report.domainId;
    diag.message = std::move(message);
    return diag;
}

void emitPte(DeviceReport& report, ErrorCode code, std::string message,
             const std::vector<PathEntry>& path) {
    Diagnostic diag = makeDiag(report, code, std::move(message));
    diag.path = path;
    report.diagnostics.push_back(std::move(diag));
}

void emitIrte(DeviceReport& report, ErrorCode code, unsigned index,
              std::string message) {
    Diagnostic diag = makeDiag(report, code, std::move(message));
    diag.irteIndex = index;
    report.diagnostics.push_back(std::move(diag));
}

void walkPageTables(DeviceReport& report, const ParsedDte& dte) {
    WalkState state;
    const unsigned startLevel =
        static_cast<unsigned>(dte.mode) + 1u; // Mode 0..6 -> level 1..7
    walkTable(report, dte.rootPointer, startLevel, true, true, state);
    if (state.limitReached) {
        emit(report, ErrorCode::WalkLimitExceeded,
             "Page-table walk exceeded the configured PTE visit budget");
    }
}

void walkTable(DeviceReport& report, uint64_t tableAddress, unsigned level,
               bool parentRead, bool parentWrite, WalkState& state) {
    if (state.visitedTables.count(tableAddress) != 0) {
        emitPte(report, ErrorCode::PteCrossLevelAlias,
                "Page-table physical address is reused across levels",
                state.path);
        return;
    }
    state.visitedTables.insert(tableAddress);

    for (unsigned index = 0; index < layout::kPteEntriesPerTable; ++index) {
        if (state.pteVisits >= config_.maxPteVisits) {
            state.limitReached = true;
            return;
        }
        ++state.pteVisits;
        const uint64_t entryAddress =
            tableAddress +
            static_cast<uint64_t>(index) * layout::kPteSizeBytes;
        uint64_t entry = 0;
        if (!detail::readLe64(memory_, entryAddress, entry)) {
            PathEntry fault;
            fault.tableAddress = tableAddress;
            fault.index = index;
            fault.level = level;
            state.path.push_back(fault);
            emitPte(report, ErrorCode::PteReadFault,
                    "Page-table entry is not resident in memory",
                    state.path);
            state.path.pop_back();
            continue;
        }

        PathEntry pathEntry;
        pathEntry.tableAddress = tableAddress;
        pathEntry.index = index;
        pathEntry.level = level;
        pathEntry.entryValue = entry;
        state.path.push_back(pathEntry);

        if ((entry & (uint64_t{1} << layout::pte::bitPresent)) == 0) {
            state.path.pop_back();
            continue;
        }
        if ((entry & layout::pte::reservedMask) != 0) {
            emitPte(report, ErrorCode::PteReservedBitSet,
                    "Reserved PTE bit is non-zero", state.path);
            state.path.pop_back();
            continue;
        }
        if (config_.checkIgnoredBits &&
            (entry & layout::maskRange64(52, 63)) != 0) {
            emitPte(report, ErrorCode::PteReservedBitSet,
                    "Ignored high PTE bits are non-zero in strict mode",
                    state.path);
            state.path.pop_back();
            continue;
        }

        const uint64_t nextLevel =
            (entry & layout::pte::nextLevelMask) >>
            layout::pte::nextLevelShift;
        const uint64_t pointer = entry & layout::pte::addressFieldMask;
        const bool entryRead =
            (entry & (uint64_t{1} << layout::pte::bitIoRead)) != 0;
        const bool entryWrite =
            (entry & (uint64_t{1} << layout::pte::bitIoWrite)) != 0;
        const bool canRead = parentRead && entryRead;
        const bool canWrite = parentWrite && entryWrite;

        if (nextLevel == 0) {
            handleLeaf(report, pointer, level, canRead, canWrite, state);
        } else {
            handlePointer(report, nextLevel, pointer, tableAddress, level,
                          canRead, canWrite, state);
        }
        state.path.pop_back();
        if (state.limitReached) {
            return;
        }
    }
}

void handleLeaf(DeviceReport& report, uint64_t pointer, unsigned level,
                bool canRead, bool canWrite, WalkState& state) {
    const unsigned boundary =
        layout::kPageShift + 9u * (level - 1u);
    int firstBit = detail::lowestSetBit(
        pointer, layout::pte::addressShift,
        layout::pte::addressShift + layout::kAddressFieldBits - 1u);
    if (firstBit < 0) {
        firstBit = static_cast<int>(boundary);
    }
    const unsigned pageShift = static_cast<unsigned>(firstBit);
    if (pageShift > boundary) {
        emitPte(report, ErrorCode::PteInvalidLargePage,
                "First-1 encoding selects a page larger than the level",
                state.path);
        return;
    }
    const uint64_t pageSize = uint64_t{1} << pageShift;
    const uint64_t base = pointer & ~(pageSize - 1u);
    if (base != pointer) {
        emitPte(report, ErrorCode::PteLargePageAlignment,
                "Large-page base is not aligned to its encoded size",
                state.path);
        return;
    }
    if (base > maxAddress_) {
        emitPte(report, ErrorCode::PtePointerOutOfRange,
                "Leaf physical address exceeds MAXPHYADDR", state.path);
        return;
    }
    const uint64_t limit = base + pageSize - 1u;
    if (limit < base || limit > maxAddress_) {
        Diagnostic diag = makeDiag(
            report, ErrorCode::DmaRangeOverflow,
            "Mapped DMA interval crosses MAXPHYADDR");
        diag.path = state.path;
        diag.range = PhysicalRange{base, maxAddress_, false, false};
        report.diagnostics.push_back(std::move(diag));
        return;
    }
    if (!canRead && !canWrite) {
        emitPte(report, ErrorCode::DmaNoPermission,
                "Effective IR/IW intersection grants no DMA access",
                state.path);
        return;
    }

    auto policy = policies_.find(report.deviceId);
    if (policy == policies_.end()) {
        return;
    }
    const DevicePolicy& devicePolicy = policy->second;
    const PhysicalRange mapped{base, limit, canRead, canWrite};
    if (!detail::containsRange(devicePolicy.ownedRanges, mapped)) {
        Diagnostic diag = makeDiag(
            report, ErrorCode::DmaOwnerViolation,
            "Mapped page lies outside tenant-owned physical memory");
        diag.path = state.path;
        diag.range = mapped;
        report.diagnostics.push_back(std::move(diag));
        return;
    }
    if (canWrite) {
        for (const PhysicalRange& prohibited :
             devicePolicy.writeProhibitedRanges) {
            if (detail::rangesOverlap(prohibited, mapped)) {
                Diagnostic diag = makeDiag(
                    report, ErrorCode::DmaWriteProhibited,
                    "Writable mapping covers a write-prohibited interval");
                diag.path = state.path;
                diag.range = mapped;
                report.diagnostics.push_back(std::move(diag));
                return;
            }
        }
    }
    report.reachableRanges.push_back(mapped);
}

void handlePointer(DeviceReport& report, uint64_t nextLevel,
                   uint64_t pointer, uint64_t tableAddress, unsigned level,
                   bool canRead, bool canWrite, WalkState& state) {
    if (nextLevel != static_cast<uint64_t>(level) - 1u) {
        emitPte(report, ErrorCode::PteInvalidNextLevel,
                "PTE NextLevel does not equal current level minus one",
                state.path);
        return;
    }
    if (pointer == 0) {
        emitPte(report, ErrorCode::PtePointerOutOfRange,
                "Non-leaf PTE contains a null table pointer", state.path);
        return;
    }
    if (!detail::isAligned(pointer, layout::kPageShift)) {
        emitPte(report, ErrorCode::PteTablePointerNotAligned,
                "Next-level table pointer is not 4 KiB aligned",
                state.path);
        return;
    }
    if (pointer > maxAddress_) {
        emitPte(report, ErrorCode::PtePointerOutOfRange,
                "Next-level table pointer exceeds MAXPHYADDR", state.path);
        return;
    }
    if (pointer == tableAddress) {
        emitPte(report, ErrorCode::PteSelfLoop,
                "PTE points back to its own page table", state.path);
        return;
    }
    if (state.visitedTables.count(pointer) != 0) {
        emitPte(report, ErrorCode::PteCrossLevelAlias,
                "PTE reuses an ancestor page-table physical address",
                state.path);
        return;
    }
    walkTable(report, pointer, static_cast<unsigned>(nextLevel),
              canRead, canWrite, state);
}

void checkInterruptTable(DeviceReport& report, const DevicePolicy& policy,
                         const ParsedDte& dte) {
    if (dte.irtPointer == 0) {
        emit(report, ErrorCode::DteIrtOutOfRange,
             "Interrupt Remapping Table root pointer is null");
        return;
    }
    if (!detail::isAligned(dte.irtPointer, layout::kPageShift)) {
        emit(report, ErrorCode::DteIrtNotAligned,
             "Interrupt Remapping Table root is not 4 KiB aligned");
        return;
    }
    if (!inHostRange(dte.irtPointer)) {
        emit(report, ErrorCode::DteIrtOutOfRange,
             "Interrupt Remapping Table root exceeds MAXPHYADDR");
        return;
    }
    const bool vapic = dte.intCtl == layout::dte::kIntCtlVapicIrte;
    for (unsigned index = 0; index < policy.irteCount; ++index) {
        const uint64_t entryAddress =
            dte.irtPointer +
            static_cast<uint64_t>(index) * layout::kIrteSizeBytes;
        uint32_t word[4] = {};
        bool readable = true;
        for (int part = 0; part < 4; ++part) {
            if (!detail::readLe32(
                    memory_,
                    entryAddress + static_cast<uint64_t>(part * 4),
                    word[part])) {
                readable = false;
                break;
            }
        }
        if (!readable) {
            emitIrte(report, ErrorCode::IrteReadFault, index,
                     "IRTE is not resident in memory");
            continue;
        }
        if (vapic) {
            checkVapicIrte(report, policy, word, index);
        } else {
            checkBasicIrte(report, policy, word, index);
        }
    }
}

void checkBasicIrte(DeviceReport& report, const DevicePolicy& policy,
                    const uint32_t word[4], unsigned index) {
    if ((word[0] & layout::irte::b0BasicReservedMask) != 0 ||
        (word[1] & layout::irte::b1ReservedMask) != 0 ||
        (word[2] & layout::irte::b2ReservedMask) != 0 ||
        (word[3] & layout::irte::b3ReservedMask) != 0) {
        emitIrte(report, ErrorCode::IrteReservedBitSet, index,
                 "Reserved bit is non-zero in basic-format IRTE");
        return;
    }
    if ((word[0] & (1u << layout::irte::b0RemapEn)) == 0) {
        emitIrte(report, ErrorCode::IrteRemapDisabled, index,
                 "RemapEn is clear: entry does not enforce remapping");
        return;
    }
    const unsigned intType =
        (word[0] & layout::irte::b0IntTypeMask) >>
        layout::irte::b0IntTypeShift;
    if (intType != layout::irte::intTypeFixed &&
        intType != layout::irte::intTypeArbitrated) {
        emitIrte(report, ErrorCode::IrteInvalidIntType, index,
                 "IntType uses a reserved encoding");
        return;
    }
    if ((word[0] & (1u << layout::irte::b0PassPostWrite)) != 0) {
        emitIrte(report, ErrorCode::IrtePassThroughFlag, index,
                 "PassPW enables unmasked pass-through posted writes");
        return;
    }
    const uint32_t destination =
        (word[2] & layout::irte::b2DestLowMask) |
        ((word[3] & layout::irte::b3DestHighMask) << 8);
    if (std::find(policy.allowedApicIds.begin(),
                  policy.allowedApicIds.end(),
                  destination) == policy.allowedApicIds.end()) {
        emitIrte(report, ErrorCode::IrteDestinationViolation, index,
                 "DestinationID is not an allowed tenant APIC ID");
        return;
    }
    const uint8_t vector =
        static_cast<uint8_t>(word[1] & layout::irte::b1VectorMask);
    if (!vectorAllowed(policy, vector)) {
        emitIrte(report, ErrorCode::IrteVectorViolation, index,
                 "Vector is outside the allowed tenant vector windows");
    }
}

bool vectorAllowed(const DevicePolicy& policy, uint8_t vector) const {
    if (policy.allowedVectors.empty()) {
        return true;
    }
    for (const VectorWindow& window : policy.allowedVectors) {
        if (vector >= window.first && vector <= window.last) {
            return true;
        }
    }
    return false;
}

void checkVapicIrte(DeviceReport& report, const DevicePolicy& policy,
                    const uint32_t word[4], unsigned index) {
    if ((word[0] & layout::irte::v0VapicReservedMask) != 0 ||
        (word[1] & layout::irte::v1ReservedMask) != 0 ||
        (word[3] & layout::irte::v3ReservedMask) != 0) {
        emitIrte(report, ErrorCode::IrteReservedBitSet, index,
                 "Reserved bit is non-zero in VAPIC-format IRTE");
        return;
    }
    if ((word[0] & (1u << layout::irte::v0SysMgt)) != 0) {
        emitIrte(report, ErrorCode::IrteSysMgtFlag, index,
                 "SysMgt requests system-management interrupt delivery");
        return;
    }
    if ((word[0] & (1u << layout::irte::b0RemapEn)) == 0) {
        emitIrte(report, ErrorCode::IrteRemapDisabled, index,
                 "RemapEn is clear on a VAPIC-format IRTE");
        return;
    }
    if ((word[0] & (1u << layout::irte::b0PassPostWrite)) != 0) {
        emitIrte(report, ErrorCode::IrtePassThroughFlag, index,
                 "PassPW enables unmasked pass-through posted writes");
        return;
    }
    const uint64_t guestField =
        static_cast<uint64_t>(word[2]) |
        (static_cast<uint64_t>(word[3] &
                               layout::irte::v3GaHighMask)
         << 32);
    const uint64_t guestPointer =
        guestField << layout::irte::v3GaFieldShift;
    if (guestPointer == 0) {
        emitIrte(report, ErrorCode::IrteGuestPointerOutOfRange, index,
                 "VAPIC GA root pointer is null");
        return;
    }
    if (!detail::isAligned(guestPointer, layout::kPageShift)) {
        emitIrte(report, ErrorCode::IrteGuestPointerNotAligned, index,
                 "VAPIC GA root pointer is not 4 KiB aligned");
        return;
    }
    if (!inHostRange(guestPointer)) {
        emitIrte(report, ErrorCode::IrteGuestPointerOutOfRange, index,
                 "VAPIC GA root pointer exceeds MAXPHYADDR");
        return;
    }
    if (policy.vapicGuestOwned) {
        const PhysicalRange guestPage{
            guestPointer, guestPointer + layout::kPageSize - 1u,
            true, true};
        if (!detail::containsRange(policy.ownedRanges, guestPage)) {
            Diagnostic diag = makeDiag(
                report, ErrorCode::IrteGuestOwnerViolation,
                "VAPIC GA target page lies outside tenant-owned memory");
            diag.irteIndex = index;
            diag.range = guestPage;
            report.diagnostics.push_back(std::move(diag));
        }
    }
}
