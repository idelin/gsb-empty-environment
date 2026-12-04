// End-to-end demonstration of the erp6696 RFC 6696 server engine.
//
// Simulates a WLAN AC fast-roaming ER server:
//   1. provision a peer/domain EMSK after a prior full EAP authentication;
//   2. build a signed EAP-Initiate/Re-auth (fast re-authentication);
//   3. process it and obtain the authenticated Finish + session rMSK;
//   4. show SEQ replay, cryptosuite downgrade and cross-domain confusion being
//      blocked.

#include "erp6696/erp6696.hpp"

#include <cstdio>
#include <string>

using namespace erp6696;

namespace {

Bytes demo_emsk() {
  // In a real deployment this is the EMSK produced by the full EAP method
  // (RFC 5247), delivered to the ER server over a protected channel.
  Bytes emsk(kKeyLength);
  for (std::size_t i = 0; i < emsk.size(); ++i) {
    emsk[i] = static_cast<std::uint8_t>(0x40 + i);
  }
  return emsk;
}

Bytes make_signed_initiate(const std::string &nai, std::uint16_t seq,
                          std::uint8_t flags, const Bytes &emsk,
                          std::string_view realm,
                          Cryptosuite suite = Cryptosuite::HmacSha256_128) {
  const KeyHierarchy keys =
      derive_key_hierarchy(emsk, realm, seq, suite);
  PacketBuilder builder(kCodeInitiateReauth, 0x21, flags, seq);
  builder.add_key_name_nai(nai);
  return builder.build(keys.rik, suite);
}

void report(const char *label, const ServerProcessResult &result) {
  if (result.accepted) {
    std::printf("[ACCEPT] %s -> rMSK=%s, finish=%zu bytes\n", label,
                to_hex(result.keys.rmsk).c_str(), result.finish_packet.size());
  } else {
    std::printf("[BLOCK ] %s -> %s (%s)\n", label,
                error_string(result.error), result.detail.c_str());
  }
}

} // namespace

int main() {
  const std::string realm = "roam.example.com";
  const std::string nai = "fast-roam-user@roam.example.com";
  const Bytes emsk = demo_emsk();

  ErpServer server;
  server.register_peer(PeerCredential{"fast-roam-user", realm, emsk});

  std::printf("== RFC 6696 EAP-ERP fast re-authentication demo ==\n");

  // 1) Normal fast re-auth with lifetime request (L flag), SEQ=1.
  const Bytes initiate =
      make_signed_initiate(nai, 1, kFlagLifetime, emsk, realm);
  ServerProcessResult ok = server.process(initiate);
  report("normal re-auth SEQ=1 (L)", ok);

  // The AC would now deliver ok.keys.rmsk to the target AP for 802.11
  // association; the Finish packet is relayed to the peer.
  if (ok.accepted) {
    const ParseResult finish = parse_packet(ok.finish_packet);
    std::printf("         Finish: code=%u id=%u flags=0x%02x seq=%u cs=%u "
                "tag=%zu bytes, lifetimes rRK=%u rMSK=%u\n",
                unsigned(finish.packet.code), unsigned(finish.packet.identifier),
                unsigned(finish.packet.flags), unsigned(finish.packet.seq),
                unsigned(finish.packet.cryptosuite),
                finish.packet.authentication_tag.size(),
                ok.rrk_lifetime_seconds, ok.rmsk_lifetime_seconds);
  }

  // 2) Replay of the exact same SEQ=1 packet.
  report("replayed SEQ=1", server.process(initiate));

  // 3) SEQ rollback to 0 with a freshly valid tag.
  const Bytes rollback = make_signed_initiate(nai, 0, 0x00, emsk, realm);
  report("rollback SEQ=0", server.process(rollback));

  // 4) Forward SEQ=2 works.
  const Bytes next = make_signed_initiate(nai, 2, 0x00, emsk, realm);
  report("forward SEQ=2", server.process(next));

  // 5) Cryptosuite downgrade to HMAC-SHA256-64 (suite 1).  The attacker uses
  //    the suite-1-derived rIK and an 8-byte tag; the default policy blocks it.
  const Bytes downgrade =
      make_signed_initiate(nai, 3, 0x00, emsk, realm,
                           Cryptosuite::HmacSha256_64);
  report("cryptosuite downgrade cs=1", server.process(downgrade));

  // 6) Cross-domain forged keyName-NAI (unknown realm).
  const Bytes foreign =
      make_signed_initiate("intruder@other-domain.test", 1, 0x00, emsk,
                           "other-domain.test");
  report("cross-domain NAI", server.process(foreign));

  // 7) Cross-domain key confusion: NAI of the registered realm but a tag made
  //    with a different domain's EMSK.
  Bytes other_emsk(kKeyLength, 0x09);
  const Bytes confused =
      make_signed_initiate(nai, 3, 0x00, other_emsk, realm);
  report("cross-domain key confusion", server.process(confused));

  std::printf("== demo complete ==\n");
  return ok.accepted ? 0 : 1;
}
