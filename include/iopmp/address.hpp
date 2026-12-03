#pragma once

#include "types.hpp"

namespace iopmp {

// Physical-address geometry of the IOPMP instance.
//
// addrBits: implemented physical address width (e.g. 32 or 64).
// granuleShift (G): 2^G byte minimum matching granule. The hardware address
//                   registers hold pa >> G. G == 0 selects the native 4-byte
//                   granule and is the only configuration that permits NA4.
struct AddressGeometry {
    unsigned addrBits = 32;
    unsigned granuleShift = 0;  // G

    static Result<AddressGeometry> create(unsigned addressBits,
                                          unsigned granuleShift);

    std::uint64_t granule() const;
    std::uint64_t addressSpaceTop() const;  // first byte beyond the PA window
    std::uint64_t registerMask() const;     // mask of the packed address reg
    bool isPaInRange(Pa address) const;
};

bool isPowerOfTwo(std::uint64_t value);

// Returns log2(value); value is required to be a non-zero power of two.
unsigned exactLog2(std::uint64_t value);

bool isAligned(Pa address, std::uint64_t alignment);

// Pack a physical address into an address register (pa >> G) after range and
// granule alignment checks.
Result<std::uint64_t> encodeTorTop(Pa top, const AddressGeometry& geom);
Result<std::uint64_t> encodeNa4(Pa base, const AddressGeometry& geom);

// NAPOT region is [base, base + size) with size a power of two >= 2*granule.
Result<std::uint64_t> encodeNapot(Pa base, std::uint64_t size,
                                  const AddressGeometry& geom);

struct Region {
    Pa base = 0;
    Pa top = 0;  // exclusive

    bool empty() const { return top <= base; }
    bool contains(Pa address) const { return address >= base && address < top; }
};

// Decode the hardware register value of a configured entry into a byte region.
Result<Region> decodeRegion(AddressMode mode, std::uint64_t addressReg,
                            std::uint64_t previousReg,
                            const AddressGeometry& geom);

inline Result<AddressGeometry> AddressGeometry::create(
    unsigned addressBits, unsigned granuleShift) {
    if (addressBits < 4 || addressBits > 63) {
        return Status::UnsupportedGeometry;
    }
    if (granuleShift >= addressBits - 1) {
        return Status::UnsupportedGeometry;
    }
    return AddressGeometry{addressBits, granuleShift};
}

inline std::uint64_t AddressGeometry::granule() const {
    return std::uint64_t{1} << (granuleShift + 2);
}

inline std::uint64_t AddressGeometry::addressSpaceTop() const {
    return std::uint64_t{1} << addrBits;
}

inline std::uint64_t AddressGeometry::registerMask() const {
    const unsigned regBits = addrBits - (granuleShift + 2);
    if (regBits >= 64) {
        return ~std::uint64_t{0};
    }
    return (std::uint64_t{1} << regBits) - 1u;
}

inline bool AddressGeometry::isPaInRange(Pa address) const {
    return address < addressSpaceTop();
}

inline bool isPowerOfTwo(std::uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

inline unsigned exactLog2(std::uint64_t value) {
    unsigned bit = 0;
    while ((std::uint64_t{1} << bit) != value) {
        ++bit;
    }
    return bit;
}

inline bool isAligned(Pa address, std::uint64_t alignment) {
    return isPowerOfTwo(alignment) && (address & (alignment - 1)) == 0;
}

inline Result<std::uint64_t> encodeTorTop(Pa top,
                                          const AddressGeometry& geom) {
    if (!geom.isPaInRange(top)) {
        return Status::OutOfRange;
    }
    if (!isAligned(top, geom.granule())) {
        return Status::MisalignedBoundary;
    }
    return (top >> (geom.granuleShift + 2)) & geom.registerMask();
}

inline Result<std::uint64_t> encodeNa4(Pa base,
                                       const AddressGeometry& geom) {
    if (geom.granuleShift != 0) {
        return Status::ModeUnsupported;
    }
    if (!geom.isPaInRange(base) || base + 4 > geom.addressSpaceTop()) {
        return Status::OutOfRange;
    }
    if (!isAligned(base, geom.granule())) {
        return Status::MisalignedBoundary;
    }
    return (base >> 2) & geom.registerMask();
}

inline Result<std::uint64_t> encodeNapot(Pa base, std::uint64_t size,
                                         const AddressGeometry& geom) {
    const std::uint64_t granule = geom.granule();
    if (size < 2 * granule || !isPowerOfTwo(size)) {
        return Status::InvalidArgument;
    }
    if (size >= geom.addressSpaceTop()) {
        return Status::OutOfRange;
    }
    if (!isAligned(base, size)) {
        return Status::MisalignedBoundary;
    }
    if (base + size > geom.addressSpaceTop()) {
        return Status::OutOfRange;
    }

    const unsigned sizeBits = exactLog2(size);            // m
    const unsigned ones = sizeBits - (geom.granuleShift + 3);
    const std::uint64_t baseReg = (base >> (geom.granuleShift + 2))
                                  & geom.registerMask();
    const std::uint64_t onesMask =
        ones == 0 ? 0u : ((std::uint64_t{1} << ones) - 1u);
    return (baseReg & ~onesMask) | onesMask;
}

inline Result<Region> decodeRegion(AddressMode mode,
                                   std::uint64_t addressReg,
                                   std::uint64_t previousReg,
                                   const AddressGeometry& geom) {
    const std::uint64_t granule = geom.granule();
    const std::uint64_t regMask = geom.registerMask();
    addressReg &= regMask;
    previousReg &= regMask;

    switch (mode) {
        case AddressMode::Off:
            return Region{};

        case AddressMode::Tor: {
            const Pa low = previousReg * granule;
            const Pa high = addressReg * granule;
            if (high <= low) {
                return Region{};
            }
            return Region{low, high};
        }

        case AddressMode::Na4: {
            if (geom.granuleShift != 0) {
                return Status::ModeUnsupported;
            }
            const Pa base = addressReg * 4u;
            return Region{base, base + 4u};
        }

        case AddressMode::Napot: {
            unsigned trailingOnes = 0;
            std::uint64_t reg = addressReg;
            while ((reg & 1u) != 0u) {
                ++trailingOnes;
                reg >>= 1;
            }
            const std::uint64_t size =
                std::uint64_t{1}
                << (trailingOnes + geom.granuleShift + 3);
            const std::uint64_t onesMask =
                trailingOnes == 0
                    ? 0u
                    : ((std::uint64_t{1} << trailingOnes) - 1u);
            const Pa base = (addressReg & ~onesMask) * granule;
            return Region{base, base + size};
        }
    }
    return Status::InvalidArgument;
}

}  // namespace iopmp
