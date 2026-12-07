#pragma once

#include "vtl/types.hpp"

#include <string>

namespace vtl {

// 某一个 VTL 的二级地址转换权限位：读 / 写 / 用户态执行 / 内核态执行。
struct PagePerms {
    bool read = false;
    bool write = false;
    bool userExecute = false;
    bool kernelExecute = false;

    bool allows(Access access) const {
        switch (access) {
        case Access::Read: return read;
        case Access::Write: return write;
        case Access::UserExecute: return userExecute;
        case Access::KernelExecute: return kernelExecute;
        }
        return false;
    }

    PagePerms intersect(const PagePerms& other) const {
        return PagePerms{read && other.read,
                         write && other.write,
                         userExecute && other.userExecute,
                         kernelExecute && other.kernelExecute};
    }

    bool operator==(const PagePerms& other) const {
        return read == other.read && write == other.write &&
               userExecute == other.userExecute &&
               kernelExecute == other.kernelExecute;
    }

    bool operator!=(const PagePerms& other) const { return !(*this == other); }

    std::string toString() const {
        std::string result = "{";
        if (read) result += "R,";
        if (write) result += "W,";
        if (userExecute) result += "UX,";
        if (kernelExecute) result += "KX,";
        if (result.size() > 1) result.pop_back();
        result += "}";
        return result;
    }
};

struct VtlPermissions {
    PagePerms vtl0;
    PagePerms vtl1;

    bool operator==(const VtlPermissions& other) const {
        return vtl0 == other.vtl0 && vtl1 == other.vtl1;
    }
};

// 把保护掩码展开为等价的权限位，便于与 VTL0 SLAT 权限做 AND 压制。
inline PagePerms maskPerms(ProtectionMask mask) {
    MaskBits bits = maskAllowedBits(mask);
    return PagePerms{bits.read, bits.write, bits.userExecute, bits.kernelExecute};
}

} // namespace vtl
