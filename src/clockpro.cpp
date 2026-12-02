#include "clockpro/clockpro.h"

namespace clockpro {

// Explicit instantiation for the most common embedded use case (integer page
// ids). Other key types still work via the header-only template.
template class ClockProEngine<int>;
template class ClockProEngine<unsigned int>;
template class ClockProEngine<uint64_t>;

} // namespace clockpro
