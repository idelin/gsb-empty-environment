#include "gsb/generalized_eigensolver.hpp"

namespace gsb {

SolverError::SolverError(ErrorCode code, std::string message)
    : std::runtime_error(std::move(message)), code_(code) {}

}  // namespace gsb
