#include "tcg_opal/mbr_shadow.hpp"

#include <sstream>

namespace tcg::opal {

MbrShadowArea::MbrShadowArea(std::size_t capacityBytes)
    : capacityBytes_(capacityBytes == 0 ? 4096 : capacityBytes) {}

void MbrShadowArea::reseal(std::uint32_t version) {
    manifest_.magic = ShadowManifest::kMagic;
    manifest_.version = version;
    manifest_.size = image_.size();
    manifest_.digest = sha256(ByteView(image_));
    manifest_.sealed = true;
    version_ = version;
}

Status MbrShadowArea::provision(ByteView image) {
    if (image.empty()) {
        return Status::fail(OpalError::InvalidArgument, "MBR image is empty");
    }
    if (image.size() > capacityBytes_) {
        std::ostringstream out;
        out << "MBR image size " << image.size() << " exceeds shadow capacity "
            << capacityBytes_;
        return Status::fail(OpalError::MbrBounds, out.str());
    }
    image_ = image.toVector();
    reseal(version_ + 1);
    return Status::success();
}

Status MbrShadowArea::patch(std::size_t offset, ByteView data) {
    if (!manifest_.sealed) {
        return Status::fail(OpalError::MbrNotProvisioned,
                             "provision the MBR shadow before patching");
    }
    if (data.empty()) {
        return Status::success();
    }
    if (offset >= image_.size() || offset + data.size() > image_.size()) {
        return Status::fail(OpalError::MbrBounds,
                             "patch [" + std::to_string(offset) + ", " +
                             std::to_string(offset + data.size()) +
                             ") outside shadow image size " + std::to_string(image_.size()));
    }
    for (std::size_t i = 0; i < data.size(); ++i) {
        image_[offset + i] = data[i];
    }
    reseal(version_ + 1);
    return Status::success();
}

Result<std::vector<Byte>> MbrShadowArea::readView() const {
    if (!manifest_.sealed) {
        return Result<std::vector<Byte>>(OpalError::MbrNotProvisioned,
                                          "MBR shadow has not been provisioned");
    }
    return image_;
}

bool MbrShadowArea::verifyIntegrity() const {
    if (!manifest_.sealed || manifest_.magic != ShadowManifest::kMagic) {
        return false;
    }
    if (manifest_.size != image_.size()) {
        return false;
    }
    const Sha256Digest current = sha256(ByteView(image_));
    return constantTimeEqual(current, manifest_.digest);
}

Status MbrShadowArea::bootVerify() const {
    if (!manifest_.sealed) {
        return Status::fail(OpalError::MbrNotProvisioned,
                             "MBR shadow has not been provisioned");
    }
    if (!verifyIntegrity()) {
        return Status::fail(OpalError::MbrTampered,
                             "shadow SHA-256 does not match sealed manifest");
    }
    return Status::success();
}

void MbrShadowArea::simulateMediaTamper(std::size_t offset, Byte xorMask) {
    if (offset < image_.size()) {
        image_[offset] = static_cast<Byte>(image_[offset] ^ xorMask);
    }
}

} // namespace tcg::opal
