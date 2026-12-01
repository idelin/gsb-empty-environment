#pragma once

#include "pdfsec/pdfsec.hpp"

#include <string>

namespace pdfsec_test {

// Simulates the gateway's PKCS#7 callback. The library only checks structure;
// real deployments supply a CMS/PKCS#7 verifier here.
inline pdfsec::Options accept_all_options(int* call_count = nullptr,
                                         bool accept = true) {
  pdfsec::Options options;
  options.crypto = [call_count, accept](const pdfsec::CryptoInput& input,
                                       std::string& error) -> bool {
    if (call_count != nullptr) ++(*call_count);
    if (!accept) {
      error = "simulated PKCS#7 cryptographic verification failure";
      return false;
    }
    if (input.contents.size() < 4) {
      error = "mock callback: signature value too short";
      return false;
    }
    return true;
  };
  return options;
}

}  // namespace pdfsec_test
