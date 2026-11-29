#ifndef EBPF_VERIFY_HPP
#define EBPF_VERIFY_HPP

#include "ebpf/branch.hpp"
#include "ebpf/bounds.hpp"
#include "ebpf/machine.hpp"
#include "ebpf/ops.hpp"
#include "ebpf/reg.hpp"
#include "ebpf/tnum.hpp"

namespace ebpf {

// Defined by the optional compiled companion library.  Header-only users do
// not need to reference it.
const char* library_version() noexcept;

} // namespace ebpf

#endif
