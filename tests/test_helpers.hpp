#pragma once

#include "vtl/vtl.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vtl_test {

inline vtl::VtlMemoryCore makeCore(bool hvciEnabled = true) {
    vtl::CoreConfig config;
    config.hvciEnabled = hvciEnabled;
    config.entryAlignment = vtl::kPageSize4K;
    return vtl::VtlMemoryCore(config);
}

inline vtl::PagePerms perms(bool read, bool write, bool userExec,
                            bool kernelExec) {
    return vtl::PagePerms{read, write, userExec, kernelExec};
}

inline const vtl::PagePerms kPermsAll{true, true, true, true};
inline const vtl::PagePerms kPermsReadWrite{true, true, false, false};
inline const vtl::PagePerms kPermsReadOnly{true, false, false, false};
inline const vtl::PagePerms kPermsKernelCode{true, false, false, true};

inline std::vector<uint8_t> makeCodeBytes(uint8_t seed, std::size_t length) {
    std::vector<uint8_t> code(length);
    for (std::size_t i = 0; i < length; ++i) {
        code[i] = static_cast<uint8_t>(seed + static_cast<uint8_t>(i * 7U) +
                                        static_cast<uint8_t>(i >> 3));
    }
    return code;
}

inline std::size_t protectedIndex(vtl::ProtectedRegister reg) {
    return static_cast<std::size_t>(reg);
}

} // namespace vtl_test
