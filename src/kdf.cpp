#include "gsb/mesh/kdf.hpp"

#include <cstring>

namespace gsb::mesh {

namespace {

MeshStatus s1_label(const AesEcbCallback& aes, ByteSpan label, AesBlock& salt) {
    const AesKey zero_key{};
    return aes_cmac(aes, zero_key, label, salt);
}

} // namespace

MeshStatus derive_k2(const AesEcbCallback& aes,
                     const AesKey& net_key,
                     ByteSpan p,
                     NetKeyMaterial& material) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }

    static constexpr Byte kSmk2[] = {'s', 'm', 'k', '2'};
    AesBlock salt{};
    MeshStatus status = s1_label(aes, ByteSpan(kSmk2, sizeof(kSmk2)), salt);
    if (status != MeshStatus::Ok) {
        return status;
    }

    AesBlock t{};
    status = aes_cmac(aes, salt, ByteSpan(net_key.data(), net_key.size()), t);
    if (status != MeshStatus::Ok) {
        return status;
    }

    Bytes stage;
    stage.reserve(p.size() + 1);
    stage.insert(stage.end(), p.begin(), p.end());
    stage.push_back(0x01u);

    AesBlock t1{};
    status = aes_cmac(aes, t, stage, t1);
    if (status != MeshStatus::Ok) {
        return status;
    }

    stage.clear();
    stage.reserve(kAesBlockSize + p.size() + 1);
    stage.insert(stage.end(), t1.begin(), t1.end());
    stage.insert(stage.end(), p.begin(), p.end());
    stage.push_back(0x02u);

    AesBlock t2{};
    status = aes_cmac(aes, t, stage, t2);
    if (status != MeshStatus::Ok) {
        return status;
    }

    stage.clear();
    stage.reserve(kAesBlockSize + p.size() + 1);
    stage.insert(stage.end(), t2.begin(), t2.end());
    stage.insert(stage.end(), p.begin(), p.end());
    stage.push_back(0x03u);

    AesBlock t3{};
    status = aes_cmac(aes, t, stage, t3);
    if (status != MeshStatus::Ok) {
        return status;
    }

    Bytes output;
    output.reserve(3 * kAesBlockSize);
    output.insert(output.end(), t1.begin(), t1.end());
    output.insert(output.end(), t2.begin(), t2.end());
    output.insert(output.end(), t3.begin(), t3.end());

    material.nid = static_cast<Byte>(output[0] & 0x7Fu);
    std::memcpy(material.encryption_key.data(), output.data() + 1, kAesKeySize);
    std::memcpy(material.privacy_key.data(), output.data() + 17, kAesKeySize);
    return MeshStatus::Ok;
}

MeshStatus derive_primary_network_material(const AesEcbCallback& aes,
                                           const AesKey& net_key,
                                           NetKeyMaterial& material) {
    const Byte primary_p = 0x00u;
    return derive_k2(aes, net_key, ByteSpan(&primary_p, 1), material);
}

MeshStatus derive_k4_aid(const AesEcbCallback& aes,
                         const AesKey& app_key,
                         Byte& aid) {
    if (!aes.valid()) {
        return MeshStatus::AesCallbackMissing;
    }

    static constexpr Byte kSmk4[] = {'s', 'm', 'k', '4'};
    static constexpr Byte kId6[] = {'i', 'd', '6', 0x01u};

    AesBlock salt{};
    MeshStatus status = s1_label(aes, ByteSpan(kSmk4, sizeof(kSmk4)), salt);
    if (status != MeshStatus::Ok) {
        return status;
    }

    AesBlock t{};
    status = aes_cmac(aes, salt, ByteSpan(app_key.data(), app_key.size()), t);
    if (status != MeshStatus::Ok) {
        return status;
    }

    AesBlock mac{};
    status = aes_cmac(aes, t, ByteSpan(kId6, sizeof(kId6)), mac);
    if (status != MeshStatus::Ok) {
        return status;
    }

    aid = static_cast<Byte>(mac[0] & 0x3Fu);
    return MeshStatus::Ok;
}

} // namespace gsb::mesh
