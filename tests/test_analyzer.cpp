#include "aes128_ref.hpp"
#include "test_framework.hpp"
#include "whart/analyzer.hpp"
#include "whart/frames.hpp"

#include <cstdint>
#include <vector>

namespace {

constexpr std::uint16_t kNetworkId = 0x1ABC;
constexpr std::uint64_t kDeviceEui = 0x0011223344556677ULL;
constexpr std::uint16_t kDeviceNickname = 0x1234;
constexpr std::uint64_t kGatewayEui = 0xAABBCCDDEEFF0011ULL;
constexpr std::uint16_t kGatewayNickname = 0x0001;

whart::Key make_key(std::uint8_t base) {
  whart::Key key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>(base + i);
  }
  return key;
}

whart::Key join_key() { return make_key(0x00); }
whart::Key network_key() { return make_key(0x10); }
whart::Key session_key() { return make_key(0x20); }

whart::Address device_nickname() {
  return whart::Address::from_nickname(kDeviceNickname);
}
whart::Address gateway_nickname() {
  return whart::Address::from_nickname(kGatewayNickname);
}
whart::Address gateway_eui() { return whart::Address::from_eui64(kGatewayEui); }

whart::GatewayAnalyzer make_analyzer(std::uint32_t window = 16) {
  whart::GatewayConfig config;
  config.replay_window = window;
  whart::GatewayAnalyzer analyzer(whart_test::make_aes128(), config);
  analyzer.set_network_key(network_key());
  analyzer.allow_network_id(kNetworkId);

  whart::NodeRegistration device;
  device.eui64 = kDeviceEui;
  device.nickname = kDeviceNickname;
  device.join_key = join_key();
  device.session_key = session_key();
  device.joined = true;
  CHECK(analyzer.register_node(device));

  whart::NodeRegistration gateway;
  gateway.eui64 = kGatewayEui;
  gateway.nickname = kGatewayNickname;
  CHECK(analyzer.register_node(gateway));
  return analyzer;
}

whart::GatewayAnalyzer make_unjoined_analyzer() {
  whart::GatewayConfig config;
  config.replay_window = 16;
  whart::GatewayAnalyzer analyzer(whart_test::make_aes128(), config);
  analyzer.set_network_key(network_key());
  analyzer.allow_network_id(kNetworkId);

  whart::NodeRegistration device;
  device.eui64 = kDeviceEui;
  device.nickname = kDeviceNickname;
  device.join_key = join_key();
  device.joined = false;
  CHECK(analyzer.register_node(device));

  whart::NodeRegistration gateway;
  gateway.eui64 = kGatewayEui;
  gateway.nickname = kGatewayNickname;
  CHECK(analyzer.register_node(gateway));
  return analyzer;
}

std::vector<std::uint8_t> build_npdu(
    std::uint64_t asn, std::uint16_t netid, std::uint8_t ttl,
    std::uint16_t asn_lsb, const std::vector<std::uint16_t>& route,
    whart::KeyType key_type, const whart::Key& key,
    const std::vector<std::uint8_t>& application_payload) {
  whart::NpduSpec spec;
  spec.ttl = ttl;
  spec.asn_lsb = asn_lsb;
  spec.dst = gateway_nickname();
  spec.src = device_nickname();
  spec.route = route;
  spec.secured = true;
  spec.key_type = key_type;
  spec.payload = application_payload;

  std::vector<std::uint8_t> npdu;
  const auto status = whart::encode_npdu(whart_test::make_aes128(), key, asn,
                                         netid, spec, npdu);
  CHECK(status == whart::Status::Ok);
  return npdu;
}

std::vector<std::uint8_t> build_dl_around(
    std::uint64_t asn, std::uint16_t netid, whart::DlpduType type,
    const whart::Address& dst, const whart::Address& src,
    whart::KeyType key_type, const whart::Key& key,
    const std::vector<std::uint8_t>& payload) {
  whart::DlpduSpec spec;
  spec.type = type;
  spec.asn = asn;
  spec.network_id = netid;
  spec.dst = dst;
  spec.src = src;
  spec.priority = 1;
  spec.secured = true;
  spec.key_type = key_type;
  spec.payload = payload;

  std::vector<std::uint8_t> frame;
  const auto status =
      whart::encode_dlpdu(whart_test::make_aes128(), key, spec, frame);
  CHECK(status == whart::Status::Ok);
  return frame;
}

std::vector<std::uint8_t> build_data_frame(
    std::uint64_t asn, std::uint8_t ttl, std::uint16_t asn_lsb,
    const std::vector<std::uint16_t>& route, whart::KeyType dl_key_type,
    const whart::Key& dl_key, whart::KeyType npdu_key_type,
    const whart::Key& npdu_key,
    const std::vector<std::uint8_t>& application_payload = {0xDE, 0xAD, 0x01,
                                                            0x02}) {
  const auto npdu =
      build_npdu(asn, kNetworkId, ttl, asn_lsb, route, npdu_key_type, npdu_key,
                 application_payload);
  return build_dl_around(asn, kNetworkId, whart::DlpduType::Data,
                         gateway_nickname(), device_nickname(), dl_key_type,
                         dl_key, npdu);
}

}  // namespace

WHART_TEST(compliant_dual_layer_frame_decodes_and_replays) {
  auto analyzer = make_analyzer();
  const std::uint64_t asn = 0x000000012345ULL;
  const std::vector<std::uint8_t> app = {0x01, 0x02, 0x03, 0x04};
  const auto frame =
      build_data_frame(asn, 64, 0x2345, {0x0102, 0x0304},
                       whart::KeyType::Session, session_key(),
                       whart::KeyType::Session, session_key(), app);

  auto result = analyzer.analyze(whart::view(frame));
  CHECK(result.status == whart::Status::Ok);
  CHECK_EQ(result.asn, asn);
  CHECK(result.dlpdu.type == whart::DlpduType::Data);
  CHECK(result.dlpdu.key_type == whart::KeyType::Session);
  CHECK(result.npdu.key_type == whart::KeyType::Session);
  CHECK_EQ(result.npdu.ttl, 64U);
  CHECK_EQ(result.npdu.asn_lsb, 0x2345U);
  CHECK_EQ(result.npdu.route.size(), 2U);
  CHECK_EQ(result.application_payload.size(), app.size());
  for (std::size_t i = 0; i < app.size(); ++i) {
    CHECK_EQ(result.application_payload[i], app[i]);
  }
  const auto high = analyzer.asn_high_water(device_nickname());
  CHECK(high.has_value());
  CHECK_EQ(*high, asn);

  auto replay = analyzer.analyze(whart::view(frame));
  CHECK(replay.status == whart::Status::Replay);
}

WHART_TEST(link_mic_tamper_is_rejected) {
  auto analyzer = make_analyzer();
  auto frame = build_data_frame(100, 64, 100, {}, whart::KeyType::Session,
                                session_key(), whart::KeyType::Session,
                                session_key());
  frame.back() ^= 0x01U;
  const auto result = analyzer.analyze(whart::view(frame));
  CHECK(result.status == whart::Status::LinkMicFailure);
}

WHART_TEST(network_mic_tamper_is_rejected) {
  auto analyzer = make_analyzer();
  const std::uint64_t asn = 500;
  auto npdu = build_npdu(asn, kNetworkId, 64,
                         static_cast<std::uint16_t>(asn & 0xFFFFU), {},
                         whart::KeyType::Session, session_key(),
                         {0x10, 0x20, 0x30});
  npdu.back() ^= 0x80U;
  auto frame = build_dl_around(asn, kNetworkId, whart::DlpduType::Data,
                               gateway_nickname(), device_nickname(),
                               whart::KeyType::Session, session_key(), npdu);

  const auto result = analyzer.analyze(whart::view(frame));
  CHECK(result.status == whart::Status::NetworkMicFailure);
}

WHART_TEST(asn_replay_window_and_sliding_history) {
  auto analyzer = make_analyzer(16);
  const auto frame_1000 =
      build_data_frame(1000, 64, 1000, {}, whart::KeyType::Session,
                       session_key(), whart::KeyType::Session, session_key());
  const auto frame_990 =
      build_data_frame(990, 64, 990, {}, whart::KeyType::Session,
                       session_key(), whart::KeyType::Session, session_key());
  const auto frame_900 =
      build_data_frame(900, 64, 900, {}, whart::KeyType::Session,
                       session_key(), whart::KeyType::Session, session_key());

  CHECK(analyzer.analyze(whart::view(frame_1000)).status == whart::Status::Ok);
  CHECK(analyzer.analyze(whart::view(frame_990)).status == whart::Status::Ok);
  CHECK(analyzer.analyze(whart::view(frame_990)).status == whart::Status::Replay);
  CHECK(analyzer.analyze(whart::view(frame_900)).status ==
        whart::Status::AsnOutOfWindow);
}

WHART_TEST(asn_lsb_mismatch_is_rejected) {
  auto analyzer = make_analyzer();
  const auto frame = build_data_frame(0x12345, 64, 0x9999, {},
                                      whart::KeyType::Session, session_key(),
                                      whart::KeyType::Session, session_key());
  const auto result = analyzer.analyze(whart::view(frame));
  CHECK(result.status == whart::Status::AsnLsbMismatch);
}

WHART_TEST(joined_node_join_key_downgrade_is_blocked) {
  {
    auto analyzer = make_analyzer();
    const auto frame = build_data_frame(700, 64, 700, {},
                                        whart::KeyType::Join, join_key(),
                                        whart::KeyType::Join, join_key());
    CHECK(analyzer.analyze(whart::view(frame)).status ==
          whart::Status::JoinKeyDowngrade);
  }
  {
    auto analyzer = make_analyzer();
    const auto frame = build_data_frame(701, 64, 701, {},
                                        whart::KeyType::Session, session_key(),
                                        whart::KeyType::Join, join_key());
    CHECK(analyzer.analyze(whart::view(frame)).status ==
          whart::Status::JoinKeyDowngrade);
  }
}

WHART_TEST(join_completion_switches_to_session_key) {
  auto analyzer = make_unjoined_analyzer();
  const auto join_frame = build_data_frame(800, 64, 800, {},
                                           whart::KeyType::Join, join_key(),
                                           whart::KeyType::Join, join_key());
  CHECK(analyzer.analyze(whart::view(join_frame)).status == whart::Status::Ok);

  CHECK(analyzer.complete_join(device_nickname(), session_key()));
  CHECK(analyzer.is_joined(device_nickname()));

  const auto downgrade = build_data_frame(801, 64, 801, {},
                                          whart::KeyType::Join, join_key(),
                                          whart::KeyType::Join, join_key());
  CHECK(analyzer.analyze(whart::view(downgrade)).status ==
        whart::Status::JoinKeyDowngrade);

  const auto session_frame =
      build_data_frame(802, 64, 802, {}, whart::KeyType::Session,
                       session_key(), whart::KeyType::Session, session_key());
  CHECK(analyzer.analyze(whart::view(session_frame)).status ==
        whart::Status::Ok);
}

WHART_TEST(ttl_zero_and_routing_loop_are_rejected) {
  {
    auto analyzer = make_analyzer();
    const auto frame = build_data_frame(900, 0, 900, {},
                                        whart::KeyType::Session, session_key(),
                                        whart::KeyType::Session, session_key());
    CHECK(analyzer.analyze(whart::view(frame)).status ==
          whart::Status::TtlExpired);
  }
  {
    auto analyzer = make_analyzer();
    const auto frame =
        build_data_frame(901, 64, 901, {0x0002, 0x0003, 0x0002},
                         whart::KeyType::Session, session_key(),
                         whart::KeyType::Session, session_key());
    CHECK(analyzer.analyze(whart::view(frame)).status ==
          whart::Status::RoutingLoop);
  }
}

WHART_TEST(foreign_network_broadcast_is_rejected) {
  const auto payload = std::vector<std::uint8_t>{0x11, 0x22, 0x33};
  auto analyzer = make_analyzer();

  const auto foreign = build_dl_around(
      0x777, 0xDEAD, whart::DlpduType::Advertise,
      whart::Address::broadcast_eui64(), gateway_eui(),
      whart::KeyType::Network, network_key(), payload);
  const auto rejected = analyzer.analyze(whart::view(foreign));
  CHECK(rejected.status == whart::Status::NetworkIdRejected);

  const auto allowed = build_dl_around(
      0x778, kNetworkId, whart::DlpduType::Advertise,
      whart::Address::broadcast_eui64(), gateway_eui(),
      whart::KeyType::Network, network_key(), payload);
  const auto accepted = analyzer.analyze(whart::view(allowed));
  CHECK(accepted.status == whart::Status::Ok);
  CHECK_EQ(accepted.application_payload.size(), payload.size());
}

WHART_TEST(unknown_source_is_rejected) {
  auto analyzer = make_analyzer();
  whart::DlpduSpec spec;
  spec.type = whart::DlpduType::Data;
  spec.asn = 42;
  spec.network_id = kNetworkId;
  spec.dst = gateway_nickname();
  spec.src = whart::Address::from_nickname(0x9999);
  spec.secured = true;
  spec.key_type = whart::KeyType::Session;
  spec.payload = {0x00};
  std::vector<std::uint8_t> frame;
  CHECK(whart::encode_dlpdu(whart_test::make_aes128(), session_key(), spec,
                            frame) == whart::Status::Ok);
  CHECK(analyzer.analyze(whart::view(frame)).status ==
        whart::Status::UnknownNode);
}

WHART_TEST(eui64_session_frame_is_verified) {
  auto analyzer = make_analyzer();
  const std::uint64_t asn = 0x000000022222ULL;
  const std::vector<std::uint8_t> app = {0x44, 0x55, 0x66};

  whart::NpduSpec npdu_spec;
  npdu_spec.ttl = 32;
  npdu_spec.asn_lsb = 0x2222;
  npdu_spec.dst = gateway_eui();
  npdu_spec.src = whart::Address::from_eui64(kDeviceEui);
  npdu_spec.route = {0x0005, 0x0006};
  npdu_spec.secured = true;
  npdu_spec.key_type = whart::KeyType::Session;
  npdu_spec.payload = app;
  std::vector<std::uint8_t> npdu;
  CHECK(whart::encode_npdu(whart_test::make_aes128(), session_key(), asn,
                           kNetworkId, npdu_spec, npdu) ==
        whart::Status::Ok);

  whart::DlpduSpec dl_spec;
  dl_spec.type = whart::DlpduType::Data;
  dl_spec.asn = asn;
  dl_spec.network_id = kNetworkId;
  dl_spec.dst = gateway_eui();
  dl_spec.src = whart::Address::from_eui64(kDeviceEui);
  dl_spec.secured = true;
  dl_spec.key_type = whart::KeyType::Session;
  dl_spec.payload = npdu;
  std::vector<std::uint8_t> frame;
  CHECK(whart::encode_dlpdu(whart_test::make_aes128(), session_key(), dl_spec,
                            frame) == whart::Status::Ok);

  const auto result = analyzer.analyze(whart::view(frame));
  CHECK(result.status == whart::Status::Ok);
  CHECK(result.dlpdu.src.long_form);
  CHECK(result.npdu.src.long_form);
  CHECK_EQ(result.application_payload.size(), app.size());
  for (std::size_t i = 0; i < app.size(); ++i) {
    CHECK_EQ(result.application_payload[i], app[i]);
  }
}

WHART_TEST(plaintext_data_paths_are_rejected) {
  {
    auto analyzer = make_analyzer();
    whart::DlpduSpec spec;
    spec.type = whart::DlpduType::Data;
    spec.asn = 0x333;
    spec.network_id = kNetworkId;
    spec.dst = gateway_nickname();
    spec.src = device_nickname();
    spec.secured = false;
    spec.payload = {0x00, 0x40, 0x03, 0x33, 0x00, 0x01, 0x12, 0x34};
    std::vector<std::uint8_t> frame;
    CHECK(whart::encode_dlpdu(whart_test::make_aes128(), session_key(), spec,
                              frame) == whart::Status::Ok);
    CHECK(analyzer.analyze(whart::view(frame)).status ==
          whart::Status::InsecureDlpdu);
  }
  {
    auto analyzer = make_analyzer();
    whart::NpduSpec npdu_spec;
    npdu_spec.ttl = 64;
    npdu_spec.asn_lsb = 0x444;
    npdu_spec.dst = gateway_nickname();
    npdu_spec.src = device_nickname();
    npdu_spec.secured = false;
    npdu_spec.payload = {0x10, 0x20};
    std::vector<std::uint8_t> npdu;
    CHECK(whart::encode_npdu(whart_test::make_aes128(), session_key(), 0x444,
                             kNetworkId, npdu_spec, npdu) ==
          whart::Status::Ok);

    whart::DlpduSpec dl_spec;
    dl_spec.type = whart::DlpduType::Data;
    dl_spec.asn = 0x444;
    dl_spec.network_id = kNetworkId;
    dl_spec.dst = gateway_nickname();
    dl_spec.src = device_nickname();
    dl_spec.secured = true;
    dl_spec.key_type = whart::KeyType::Session;
    dl_spec.payload = npdu;
    std::vector<std::uint8_t> frame;
    CHECK(whart::encode_dlpdu(whart_test::make_aes128(), session_key(), dl_spec,
                              frame) == whart::Status::Ok);
    CHECK(analyzer.analyze(whart::view(frame)).status ==
          whart::Status::InsecureNpdu);
  }
}
