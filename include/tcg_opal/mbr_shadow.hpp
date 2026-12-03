#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "tcg_opal/sha256.hpp"
#include "tcg_opal/types.hpp"

namespace tcg::opal {

// Protected manifest describing the expected MBR shadow view. The integrator
// is expected to mirror this structure in protected firmware/NVRAM storage;
// the library keeps it alongside the served shadow buffer.
struct ShadowManifest {
    static constexpr std::uint32_t kMagic = 0x4D425253u; // 'MBRS'

    std::uint32_t magic = kMagic;
    std::uint32_t version = 0;
    std::uint64_t size = 0;
    Sha256Digest digest{};
    bool sealed = false;
};

// Models the pre-boot MBR Shadowing view: a sector image served to the host
// before authentication plus a tamper-evident integrity manifest.
//
// Every legitimate mutation goes through provision()/patch() (the control
// plane authorizes the session first) and refreshes the manifest digest.
// Unauthorized/offline alteration of the served bytes leaves the manifest
// stale, so bootVerify() detects the tampering and the control plane fails
// closed when serving the pre-boot view.
class MbrShadowArea {
public:
    explicit MbrShadowArea(std::size_t capacityBytes = 4096);

    std::size_t capacity() const { return capacityBytes_; }
    std::size_t imageSize() const { return image_.size(); }
    bool provisioned() const { return manifest_.sealed; }
    const ShadowManifest& manifest() const { return manifest_; }
    const std::vector<Byte>& storage() const { return image_; }

    // Replace the whole shadow image and seal a fresh manifest (version 1 or
    // monotonically increasing).
    Status provision(ByteView image);

    // Authenticated in-place patch within the current image. Refreshes the
    // integrity manifest and bumps the seal version.
    Status patch(std::size_t offset, ByteView data);

    // Return a copy of the current shadow view.
    Result<std::vector<Byte>> readView() const;

    // Recompute the digest and compare against the sealed manifest.
    bool verifyIntegrity() const;

    // Boot-time gate: returns Ok only when the shadow is provisioned and the
    // view matches the sealed manifest.
    Status bootVerify() const;

    // Firmware diagnostic / test hook: mutate backing media as an undetected
    // offline tamper would. Bypasses manifest update on purpose.
    void simulateMediaTamper(std::size_t offset, Byte xorMask);

private:
    void reseal(std::uint32_t version);

    std::size_t capacityBytes_;
    std::vector<Byte> image_;
    ShadowManifest manifest_;
    std::uint32_t version_ = 0;
};

} // namespace tcg::opal
