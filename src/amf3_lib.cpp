// Compiled translation unit for the amf3 static archive. The parser itself is
// header-only (all hot paths are inline); this TU anchors the library and is
// also where future out-of-line support code can live.
#include "amf3/amf3.hpp"

namespace amf3 {

const char* library_version() noexcept {
  return kVersionString;
}

}  // namespace amf3
