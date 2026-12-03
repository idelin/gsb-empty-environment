// Minimal smoke example: wires the library with caller-injected callbacks and
// shows that malformed input produces a structured Decision instead of a
// crash.  A real RA supplies OpenSSL/HSM-backed digest and verify callbacks.

#include "scep/scep.hpp"

#include <cstdio>
#include <utility>

int main() {
  using namespace scep;

  Bytes transactionOid = encodeOid(oid::SCEP_TRANSACTION_ID);
  std::printf("SCEP transactionID OID = %s (%zu DER bytes)\n",
              decodeOid(ByteView(transactionOid)).c_str(),
              transactionOid.size());

  CryptoCallbacks callbacks;
  callbacks.digest = [](const std::string& algorithmOid, ByteView,
                         Bytes& digestOut) {
    if (algorithmOid != oid::SHA256) return false;
    digestOut.assign(32, 0xAB);  // host would call EVP_Digest here
    return true;
  };
  callbacks.verify = [](const std::string&, ByteView, ByteView, ByteView) {
    return true;  // host would verify with the RA/device public key
  };

  ScepRaService service(RaConfig{}, std::move(callbacks));
  std::printf("service ready; sample code name: %s\n",
              errorCodeName(ErrorCode::TransactionIdMismatch));

  const Bytes garbage = {0x30, 0x03, 0x01, 0x02, 0x03};
  Decision decision = service.handlePkcsReq(ByteView(garbage));
  std::printf("garbage PKCSReq -> accepted=%d code=%s\n",
              decision.accepted ? 1 : 0, errorCodeName(decision.code));

  return decision.accepted ? 1 : 0;
}
