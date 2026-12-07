#pragma once

#include <cstdint>

namespace vtl {

constexpr uint64_t kPageSize4K = 0x1000ULL;
constexpr uint64_t kPageSize2M = 0x00200000ULL;
constexpr uint64_t kFramesPerLargePage = kPageSize2M / kPageSize4K; // 512

enum class Vtl : uint8_t { Vtl0 = 0, Vtl1 = 1 };

enum class Caller : uint8_t {
    Hypervisor = 0, // 仿真平台 /  hypervisor 执行体
    Vtl0 = 1,       // 普通内核（低信任）
    Vtl1 = 2,       // 安全内核（高信任）
};

enum class PageSize : uint8_t { Size4K = 0, Size2M = 1 };

enum class TargetVtl : uint8_t { Vtl0 = 0, Vtl1 = 1 };

enum class Access : uint8_t {
    Read = 0,
    Write = 1,
    UserExecute = 2,
    KernelExecute = 3,
};

// VTL1 经 HvModifyVtlProtectionMask 施加给 VTL0 的保护策略。
enum class ProtectionMask : uint8_t {
    NoAccess = 0, // VTL0 完全不可访问
    ReadOnly = 1, // VTL0 仅可读，禁止写与执行
    ReadWrite = 2, // VTL0 可读可写；执行位仍受 VTL0 SLAT 与 HVCI 约束
    NoExecute = 3, // VTL0 可读可写，但禁止用户态/内核态执行
};

// HVCI 严格 W^X 生命周期状态。
enum class HvciState : uint8_t {
    Writable = 0,       // 可写数据态：VTL0 内核执行位强制为 0
    ExecAuthorized = 1, // 签名校验通过的内核可执行态：写位已清除
    Revoked = 2,        // 执行授权已撤销：需 TLB 刷新后才能恢复可写
};

struct MaskBits {
    bool read = false;
    bool write = false;
    bool userExecute = false;
    bool kernelExecute = false;
};

// 保护掩码对 VTL0 四类访问的压制位（与 VTL0 自身 SLAT 权限按位 AND）。
inline MaskBits maskAllowedBits(ProtectionMask mask) {
    switch (mask) {
    case ProtectionMask::NoAccess:
        return MaskBits{};
    case ProtectionMask::ReadOnly:
        return MaskBits{true, false, false, false};
    case ProtectionMask::ReadWrite:
        return MaskBits{true, true, true, true};
    case ProtectionMask::NoExecute:
        return MaskBits{true, true, false, false};
    }
    return MaskBits{};
}

inline const char* protectionMaskName(ProtectionMask mask) {
    switch (mask) {
    case ProtectionMask::NoAccess: return "NoAccess";
    case ProtectionMask::ReadOnly: return "ReadOnly";
    case ProtectionMask::ReadWrite: return "ReadWrite";
    case ProtectionMask::NoExecute: return "NoExecute";
    }
    return "Unknown";
}

inline const char* vtlName(Vtl vtl) {
    return vtl == Vtl::Vtl0 ? "VTL0" : "VTL1";
}

inline bool isPowerOfTwo(uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

inline bool isAligned(uint64_t address, uint64_t alignment) {
    return isPowerOfTwo(alignment) && (address & (alignment - 1)) == 0;
}

inline uint64_t alignDown(uint64_t address, uint64_t alignment) {
    return address & ~(alignment - 1);
}

} // namespace vtl
