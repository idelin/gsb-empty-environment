// Minimal end-to-end demonstration of nvme_dhchap: drives the full
// DH-HMAC-CHAP bidirectional handshake between a host and a controller
// gateway using the built-in pure-C++17 software crypto provider.
//
// Build: cmake --build <build-dir> --target nvme_dhchap_basic_flow

#include "nvme_dhchap/nvme_dhchap.hpp"

#include <cstring>
#include <iostream>

using namespace nvme_dhchap;

namespace {

Bytes key_from_text(const char* text) {
  return Bytes(reinterpret_cast<const std::uint8_t*>(text),
               reinterpret_cast<const std::uint8_t*>(text) +
                   std::strlen(text));
}

int fail(const std::string& stage, Error error) {
  std::cerr << "FAIL at " << stage << ": " << error_string(error) << "\n";
  return 1;
}

} // namespace

int main() {
  SoftwareCryptoProvider crypto;
  const NqnPair nqns{
      "nqn.2014-08.org.nvmexpress:uuid:demo-host-0001",
      "nqn.2026-12.example:demo-controller"};
  const Bytes host_key = key_from_text("demo-host-psk");
  const Bytes controller_key = key_from_text("demo-controller-psk");

  Policy policy; // secure defaults: SHA-2/384/512 + FFDHE, NULL forbidden,
                 // mutual authentication mandatory.

  ControllerConfig controller_config;
  controller_config.nqns = nqns;
  controller_config.policy = policy;
  controller_config.seqnum_source = []() { return 100u; };
  ControllerAuthSession controller(crypto, controller_config);

  HostConfig host_config;
  host_config.nqns = nqns;
  host_config.offered_hashes = {HashId::Sha256};
  host_config.offered_dh_groups = {DhGroupId::Ffdhe2048};
  host_config.mutual = true;
  host_config.tid_source = []() { return 0x2026; };
  host_config.seq_source = []() { return 101u; };
  HostAuthSession host(crypto, host_config);

  Bytes negotiate = host.build_negotiate();
  auto challenge = controller.on_negotiate(negotiate);
  if (!challenge) return fail("Negotiate/Challenge", challenge.error());
  std::cout << "Negotiate -> Challenge (" << challenge.value().size()
            << " bytes)\n";

  auto reply = host.on_challenge(challenge.value(), host_key);
  if (!reply) return fail("Challenge/Reply", reply.error());
  std::cout << "Challenge -> Reply (" << reply.value().size() << " bytes)\n";

  auto success1 = controller.on_reply(reply.value(), host_key, controller_key);
  if (!success1) return fail("Reply/Success1", success1.error());
  std::cout << "Reply -> Success1 (" << success1.value().size()
            << " bytes, R2 present)\n";

  auto success2 = host.on_success1(success1.value(), controller_key);
  if (!success2) return fail("Success1/Success2", success2.error());
  std::cout << "Success1 -> Success2 (" << success2.value().size()
            << " bytes)\n";

  if (!controller.on_success2(success2.value())) {
    return fail("Success2", controller.last_error());
  }

  std::cout << "Mutual DH-HMAC-CHAP authentication completed: "
            << session_state_string(controller.state()) << "\n";
  return 0;
}
