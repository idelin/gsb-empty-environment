#ifndef CMP_PARSER_INTERNAL_HPP
#define CMP_PARSER_INTERNAL_HPP

#include "cmp/cmp.hpp"

namespace cmp::detail {

bool decodeProtectionParameters(const AlgorithmIdentifier& algorithm,
                                ProtectionMechanism& mechanism,
                                std::optional<PbmpParameters>& pbmp,
                                std::optional<Pbmac1Parameters>& pbmac1,
                                Error& error);

std::optional<HashAlgorithm> certificateSignatureHash(const ByteBuffer& certificateDer);

} // namespace cmp::detail

#endif
