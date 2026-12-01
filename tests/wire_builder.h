#ifndef ECH_VERIFY_TESTS_WIRE_BUILDER_H
#define ECH_VERIFY_TESTS_WIRE_BUILDER_H

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace wb {

using Bytes = std::vector<std::uint8_t>;

inline void u16(Bytes& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xff));
  out.push_back(static_cast<std::uint8_t>(v & 0xff));
}
inline void u8(Bytes& out, std::uint8_t v) { out.push_back(v); }

inline void put(Bytes& out, const Bytes& v) {
  out.insert(out.end(), v.begin(), v.end());
}
inline void put_str(Bytes& out, const char* s) {
  out.insert(out.end(), s, s + std::strlen(s));
}

inline Bytes u16len(const Bytes& body) {
  Bytes r;
  u16(r, static_cast<std::uint16_t>(body.size()));
  put(r, body);
  return r;
}
inline Bytes u8len(const Bytes& body) {
  Bytes r;
  u8(r, static_cast<std::uint8_t>(body.size()));
  put(r, body);
  return r;
}

inline Bytes extension(std::uint16_t type, const Bytes& data) {
  Bytes r;
  u16(r, type);
  put(r, u16len(data));
  return r;
}

inline Bytes sni(const std::string& host) {
  Bytes entry;
  u8(entry, 0);  // host_name
  Bytes name(entry.begin(), entry.end());
  Bytes name_bytes;
  name_bytes.assign(host.begin(), host.end());
  put(name, u16len(name_bytes));
  Bytes server_name_list = u16len(name);
  return extension(0x0000, server_name_list);
}

// supported_versions extension for ClientHello (u8 length prefix).
inline Bytes supportedVersions(const std::vector<std::uint16_t>& versions) {
  Bytes body;
  u8(body, static_cast<std::uint8_t>(versions.size() * 2));
  for (std::uint16_t v : versions) u16(body, v);
  return extension(0x002b, body);
}

inline Bytes innerEch() {
  Bytes data{0x01};  // message_type = inner, otherwise empty
  return extension(0xfe0d, data);
}

inline Bytes outerExtensionsRefs(
    const std::vector<std::uint16_t>& types) {
  Bytes list;
  for (std::uint16_t t : types) u16(list, t);
  return extension(0xfd00, u16len(list));
}

inline Bytes padding(std::size_t n) {
  Bytes data(n, 0x00);
  return extension(0x0015, data);
}

struct OuterEchParams {
  std::uint8_t message_type = 0;
  std::uint8_t config_id = 7;
  std::uint16_t kem_id = 0x0020;
  std::vector<std::pair<std::uint16_t, std::uint16_t>> suites = {
      {0x0001, 0x0003}};  // HKDF-SHA256 / ChaCha20Poly1305
  Bytes enc = Bytes{0x01, 0x02, 0x03, 0x04};
  Bytes payload = Bytes{0x10, 0x11, 0x12, 0x13};
};

inline Bytes outerEch(const OuterEchParams& p) {
  Bytes body;
  u8(body, p.message_type);
  u8(body, p.config_id);
  u16(body, p.kem_id);
  Bytes suite_blob;
  for (auto s : p.suites) {
    u16(suite_blob, s.first);
    u16(suite_blob, s.second);
  }
  put(body, u16len(suite_blob));
  put(body, u16len(p.enc));
  put(body, u16len(p.payload));
  return extension(0xfe0d, body);
}

inline Bytes echConfig(
    std::uint8_t config_id, std::uint16_t kem_id,
    const std::vector<std::pair<std::uint16_t, std::uint16_t>>& suites,
    const std::string& public_name, std::uint8_t max_name_len = 64,
    const Bytes& public_key = Bytes{0xaa, 0xbb, 0xcc}) {
  Bytes key_config;
  u8(key_config, config_id);
  u16(key_config, kem_id);
  put(key_config, u16len(public_key));

  Bytes suite_blob;
  for (auto s : suites) {
    u16(suite_blob, s.first);
    u16(suite_blob, s.second);
  }

  Bytes contents;
  put(contents, key_config);
  put(contents, u16len(suite_blob));
  u8(contents, max_name_len);
  Bytes pn;
  pn.assign(public_name.begin(), public_name.end());
  put(contents, u8len(pn));
  put(contents, u16len(Bytes{}));  // empty ECHConfig extensions

  Bytes config;
  u16(config, 0xfe0d);
  put(config, u16len(contents));
  return config;
}

inline Bytes echConfigList(const std::vector<Bytes>& configs) {
  Bytes blob;
  for (const Bytes& c : configs) put(blob, c);
  return u16len(blob);
}

inline Bytes clientHelloBody(std::uint16_t legacy_version,
                             const Bytes& session_id,
                             const std::vector<Bytes>& extensions,
                             const Bytes& random = Bytes(32, 0x42),
                             const Bytes& cipher_suites = Bytes{0x13, 0x01},
                             const Bytes& compression = Bytes{0x00}) {
  Bytes body;
  u16(body, legacy_version);
  put(body, random);
  put(body, u8len(session_id));
  put(body, u16len(cipher_suites));
  put(body, u8len(compression));
  Bytes ext_block;
  for (const Bytes& e : extensions) put(ext_block, e);
  put(body, u16len(ext_block));
  return body;
}

inline Bytes handshake(std::uint8_t type, const Bytes& body) {
  Bytes h;
  u8(h, type);
  std::uint32_t len = static_cast<std::uint32_t>(body.size());
  h.push_back(static_cast<std::uint8_t>((len >> 16) & 0xff));
  h.push_back(static_cast<std::uint8_t>((len >> 8) & 0xff));
  h.push_back(static_cast<std::uint8_t>(len & 0xff));
  put(h, body);
  return h;
}

inline Bytes tlsRecord(const Bytes& handshake_msg) {
  Bytes rec;
  u8(rec, 22);  // handshake
  u16(rec, 0x0303);
  u16(rec, static_cast<std::uint16_t>(handshake_msg.size()));
  put(rec, handshake_msg);
  return rec;
}

inline Bytes recordForClientHello(const Bytes& body) {
  return tlsRecord(handshake(1, body));
}

}  // namespace wb

#endif  // ECH_VERIFY_TESTS_WIRE_BUILDER_H
