#include "mesh_scenario.hpp"
#include "test_framework.hpp"

#include <utility>

using namespace gsb::mesh;
using namespace gsb::mesh::test_support;

namespace {

MonitorOptions strict_options() {
    MonitorOptions options;
    options.replay.policy = ReplayPolicy::StrictMonotonic;
    return options;
}

std::vector<DeviceKeyEntry> device_keys_for(const MeshTestKeys& keys) {
    return std::vector<DeviceKeyEntry>{
        DeviceKeyEntry{"node-1201-devkey", keys.dev_key, keys.source}};
}

} // namespace

int run_monitor_scenarios_tests() {
    TestContext ctx("monitor-scenarios");
    const AesEcbCallback aes = test_aes_callback();
    MeshTestKeys keys = make_mesh_test_keys(aes);
    const MonitorOptions options = strict_options();

    GSB_CHECK(ctx, keys.net_a_material.nid != keys.net_b_material.nid);

    {
        SinglePacketSpec spec;
        spec.sequence = 0x000100u;
        BuiltSinglePacket built = build_unsegmented_packet(aes, keys, spec);
        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            device_keys_for(keys), options);
        GSB_CHECK_EQ(ctx, monitor.initialization_status(), MeshStatus::Ok);

        PacketVerdict verdict = monitor.process(ByteSpan(built.pdu));
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, verdict.segment_pending, false);
        GSB_CHECK_EQ(ctx, verdict.subnet_name, std::string("subnet-a"));
        GSB_CHECK_EQ(ctx, verdict.access.access_pdu, spec.access_pdu);
        GSB_CHECK_EQ(ctx, verdict.access.application_key, true);
        GSB_CHECK_EQ(ctx, verdict.access.aid, keys.app_a_aid);
        GSB_CHECK_EQ(ctx, verdict.access.source, keys.source);
        GSB_CHECK_EQ(ctx, verdict.access.destination, keys.destination);
        GSB_CHECK_EQ(ctx, verdict.access.iv_index, keys.iv_index);
        GSB_CHECK_EQ(ctx, verdict.seq_auth,
                     SeqAuthReplayEngine::make_seq_auth(keys.iv_index, spec.sequence));
        GSB_CHECK_EQ(ctx, monitor.replay_engine().ledger(keys.source).size(), 1u);

        PacketVerdict replay = monitor.process(ByteSpan(built.pdu));
        GSB_CHECK_EQ(ctx, replay.status, MeshStatus::Replay);
        GSB_CHECK_EQ(ctx, monitor.replay_engine().ledger(keys.source).size(), 1u);
    }

    {
        SinglePacketSpec spec;
        spec.sequence = 0x000101u;
        BuiltSinglePacket built = build_unsegmented_packet(aes, keys, spec);
        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);

        Bytes network_tampered = built.pdu;
        network_tampered[10] ^= 0x01u;
        PacketVerdict network_bad = monitor.process(ByteSpan(network_tampered));
        GSB_CHECK_EQ(ctx, network_bad.status, MeshStatus::NetMicMismatch);

        SinglePacketSpec transport_spec;
        transport_spec.sequence = 0x000102u;
        transport_spec.corrupt_trans_mic = true;
        BuiltSinglePacket transport_bad =
            build_unsegmented_packet(aes, keys, transport_spec);
        PacketVerdict transport_bad_verdict =
            monitor.process(ByteSpan(transport_bad.pdu));
        GSB_CHECK_EQ(ctx, transport_bad_verdict.status,
                     MeshStatus::TransMicMismatch);
    }

    {
        SinglePacketSpec ctl_spec;
        ctl_spec.ctl = true;
        ctl_spec.sequence = 0x000200u;
        BuiltSinglePacket ctl_packet = build_unsegmented_packet(aes, keys, ctl_spec);
        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);

        PacketVerdict long_mic = monitor.process(ByteSpan(ctl_packet.pdu));
        GSB_CHECK_EQ(ctx, long_mic.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, long_mic.network_control, true);
        GSB_CHECK_EQ(ctx, long_mic.network.net_mic_length, 8u);

        Bytes ctl_downgraded = ctl_packet.pdu;
        ctl_downgraded[1] ^= 0x80u; // Flip obfuscated CTL bit.
        PacketVerdict downgraded = monitor.process(ByteSpan(ctl_downgraded));
        GSB_CHECK_EQ(ctx, downgraded.status, MeshStatus::NetMicMismatch);

        Bytes truncated(ctl_packet.pdu.begin(), ctl_packet.pdu.end() - 4);
        PacketVerdict truncated_verdict = monitor.process(ByteSpan(truncated));
        GSB_CHECK_EQ(ctx, truncated_verdict.status, MeshStatus::NetMicMismatch);
    }

    {
        SinglePacketSpec bad_source_spec;
        bad_source_spec.source = 0x0000;
        bad_source_spec.sequence = 0x000300u;
        BuiltSinglePacket bad_source =
            build_unsegmented_packet(aes, keys, bad_source_spec);
        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);
        PacketVerdict verdict = monitor.process(ByteSpan(bad_source.pdu));
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::InvalidSourceAddress);
    }

    {
        SinglePacketSpec old_iv_spec;
        old_iv_spec.iv_index = 0x1000u;
        old_iv_spec.sequence = 0x000010u;
        BuiltSinglePacket old_iv = build_unsegmented_packet(aes, keys, old_iv_spec);

        MeshMonitor closed_monitor(
            aes,
            std::vector<SubnetConfig>{make_test_subnet_a(keys, 0x1001u, false)},
            {}, options);
        PacketVerdict closed = closed_monitor.process(ByteSpan(old_iv.pdu));
        GSB_CHECK_EQ(ctx, closed.status, MeshStatus::IvIndexOutOfWindow);

        MeshMonitor grace_monitor(
            aes,
            std::vector<SubnetConfig>{make_test_subnet_a(keys, 0x1001u, true)},
            device_keys_for(keys), options);
        PacketVerdict grace = grace_monitor.process(ByteSpan(old_iv.pdu));
        GSB_CHECK_EQ(ctx, grace.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, grace.network.previous_iv_era, true);
        GSB_CHECK_EQ(ctx, grace.access.access_pdu, old_iv.access_pdu);

        SinglePacketSpec underflow_spec;
        underflow_spec.iv_index = 0x00000001u;
        underflow_spec.sequence = 0x000001u;
        BuiltSinglePacket underflow =
            build_unsegmented_packet(aes, keys, underflow_spec);
        MeshMonitor zero_monitor(
            aes,
            std::vector<SubnetConfig>{make_test_subnet_a(keys, 0x00000000u, true)},
            {}, options);
        PacketVerdict underflow_verdict =
            zero_monitor.process(ByteSpan(underflow.pdu));
        GSB_CHECK_EQ(ctx, underflow_verdict.status,
                     MeshStatus::IvIndexOutOfWindow);
    }

    {
        SegmentPacketSpec segment_spec;
        BuiltSegmentedMessage message =
            build_segmented_packets(aes, keys, segment_spec);
        GSB_CHECK_EQ(ctx, message.segments.size(), 3u);
        GSB_CHECK_EQ(ctx, message.seq_zero, 0x1849);
        GSB_CHECK_EQ(ctx, message.segment_last, 2);

        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);

        PacketVerdict first = monitor.process(ByteSpan(message.segments[0]));
        GSB_CHECK_EQ(ctx, first.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, first.segment_pending, true);
        GSB_CHECK_EQ(ctx, first.segments_received, 1u);

        PacketVerdict second = monitor.process(ByteSpan(message.segments[1]));
        GSB_CHECK_EQ(ctx, second.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, second.segment_pending, true);
        GSB_CHECK_EQ(ctx, second.segments_received, 2u);

        PacketVerdict complete = monitor.process(ByteSpan(message.segments[2]));
        GSB_CHECK_EQ(ctx, complete.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, complete.segment_pending, false);
        GSB_CHECK_EQ(ctx, complete.segments_received, 3u);
        GSB_CHECK_EQ(ctx, complete.access.segmented, true);
        GSB_CHECK_EQ(ctx, complete.access.seq_zero, 0x1849);
        GSB_CHECK_EQ(ctx, complete.access.access_sequence, 0x645849u);
        GSB_CHECK_EQ(ctx, complete.access.access_pdu, segment_spec.access_pdu);
        GSB_CHECK_EQ(ctx, complete.access.trans_mic.size(), 4u);
        GSB_CHECK_EQ(ctx, complete.transport.segmented, true);
        GSB_CHECK_EQ(ctx, complete.transport.seq_zero, 0x1849);
        GSB_CHECK_EQ(ctx, complete.transport.segment_offset, 2);
        GSB_CHECK_EQ(ctx, complete.transport.segment_last, 2);
        GSB_CHECK_EQ(ctx, complete.transport.trans_mic_length, 4u);

        PacketVerdict segment_replay =
            monitor.process(ByteSpan(message.segments[0]));
        GSB_CHECK_EQ(ctx, segment_replay.status, MeshStatus::Replay);
    }

    {
        SegmentPacketSpec long_mic_spec;
        long_mic_spec.long_trans_mic = true;
        BuiltSegmentedMessage long_message =
            build_segmented_packets(aes, keys, long_mic_spec);
        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);
        PacketVerdict verdict;
        for (const Bytes& segment : long_message.segments) {
            verdict = monitor.process(ByteSpan(segment));
            GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::Ok);
        }
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, verdict.access.szmic, true);
        GSB_CHECK_EQ(ctx, verdict.access.trans_mic.size(), 8u);
        GSB_CHECK_EQ(ctx, verdict.access.access_pdu, long_mic_spec.access_pdu);
    }

    {
        SegmentPacketSpec short_segment_spec;
        short_segment_spec.access_pdu = hex_bytes("82010102030405060708");
        BuiltSegmentedMessage message =
            build_segmented_packets(aes, keys, short_segment_spec);
        GSB_CHECK_EQ(ctx, message.segments.size(), 2u);

        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);
        GSB_CHECK_EQ(ctx, monitor.process(ByteSpan(message.segments[0])).status,
                     MeshStatus::Ok);

        TransportHeader original_header;
        GSB_CHECK_EQ(ctx,
                     parse_transport_pdu(ByteSpan(message.segments[0]),
                                         original_header),
                     MeshStatus::Ok);

        Bytes conflicting_transport = make_segment_transport_header(
            true, keys.app_a_aid, false, message.seq_zero, 0,
            message.segment_last);
        conflicting_transport.insert(conflicting_transport.end(), 12,
                                     static_cast<Byte>(0xEE));

        NetworkSealFields conflict_network;
        conflict_network.sequence = (short_segment_spec.first_sequence + 0x2000u) &
                                    0xFFFFFFu;
        conflict_network.source = keys.source;
        conflict_network.destination = keys.destination;
        conflict_network.iv_index = keys.iv_index;
        conflict_network.transport_pdu = ByteSpan(conflicting_transport);
        Bytes conflicting_pdu;
        GSB_CHECK_EQ(ctx,
                     seal_network_pdu(aes, keys.net_a_material,
                                       conflict_network, conflicting_pdu),
                     MeshStatus::Ok);

        PacketVerdict conflict = monitor.process(ByteSpan(conflicting_pdu));
        GSB_CHECK_EQ(ctx, conflict.status, MeshStatus::SegmentConflict);
    }

    {
        SegmentPacketSpec forgery_spec;
        BuiltSegmentedMessage message =
            build_segmented_packets(aes, keys, forgery_spec);
        TransportHeader original_header;
        GSB_CHECK_EQ(ctx,
                     parse_transport_pdu(ByteSpan(message.segments[0]),
                                         original_header),
                     MeshStatus::Ok);

        Bytes forged_transport = make_segment_transport_header(
            true, keys.app_a_aid, false, 0x1234, 0, message.segment_last);
        forged_transport.insert(forged_transport.end(),
                               original_header.payload.begin(),
                               original_header.payload.end());

        NetworkSealFields forged_network;
        forged_network.sequence = forgery_spec.first_sequence;
        forged_network.source = keys.source;
        forged_network.destination = keys.destination;
        forged_network.iv_index = keys.iv_index;
        forged_network.transport_pdu = ByteSpan(forged_transport);
        Bytes forged_pdu;
        GSB_CHECK_EQ(ctx, seal_network_pdu(aes, keys.net_a_material,
                                            forged_network, forged_pdu),
                     MeshStatus::Ok);

        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);
        PacketVerdict verdict = monitor.process(ByteSpan(forged_pdu));
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::SeqZeroMismatch);
    }

    {
        SinglePacketSpec cross_nid_spec;
        cross_nid_spec.sequence = 0x000400u;
        cross_nid_spec.network_material = &keys.net_b_material;
        BuiltSinglePacket cross_nid =
            build_unsegmented_packet(aes, keys, cross_nid_spec);
        MeshMonitor only_a(aes,
                           std::vector<SubnetConfig>{
                               make_test_subnet_a(keys, keys.iv_index, false)},
                           {}, options);
        PacketVerdict verdict = only_a.process(ByteSpan(cross_nid.pdu));
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::UnknownNid);
    }

    {
        SinglePacketSpec cross_app_spec;
        cross_app_spec.sequence = 0x000401u;
        cross_app_spec.app_key = &keys.app_b;
        cross_app_spec.aid = keys.app_b_aid;
        BuiltSinglePacket cross_app =
            build_unsegmented_packet(aes, keys, cross_app_spec);
        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            {}, options);
        PacketVerdict verdict = monitor.process(ByteSpan(cross_app.pdu));
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::AppKeyNotFound);
    }

    {
        SubnetConfig subnet_a = make_test_subnet_a(keys, keys.iv_index, false);
        SubnetConfig subnet_b = make_test_subnet_b(keys, keys.iv_index, false);
        subnet_b.allowed_sources.push_back(0x2202);

        SinglePacketSpec cross_subnet_source;
        cross_subnet_source.sequence = 0x000402u;
        cross_subnet_source.source = 0x3303;
        cross_subnet_source.network_material = &keys.net_b_material;
        cross_subnet_source.app_key = &keys.app_b;
        cross_subnet_source.aid = keys.app_b_aid;
        BuiltSinglePacket packet =
            build_unsegmented_packet(aes, keys, cross_subnet_source);

        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{subnet_a, subnet_b},
                            {}, options);
        PacketVerdict verdict = monitor.process(ByteSpan(packet.pdu));
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::SourceNotAllowed);
        GSB_CHECK_EQ(ctx, verdict.subnet_name, std::string("subnet-b"));
    }

    {
        SinglePacketSpec dev_spec;
        dev_spec.sequence = 0x000500u;
        dev_spec.use_device_key = true;
        BuiltSinglePacket dev_packet =
            build_unsegmented_packet(aes, keys, dev_spec);
        MeshMonitor monitor(aes,
                            std::vector<SubnetConfig>{
                                make_test_subnet_a(keys, keys.iv_index, false)},
                            device_keys_for(keys), options);
        PacketVerdict verdict = monitor.process(ByteSpan(dev_packet.pdu));
        GSB_CHECK_EQ(ctx, verdict.status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, verdict.access.application_key, false);
        GSB_CHECK_EQ(ctx, verdict.access.aid, 0x00);
        GSB_CHECK_EQ(ctx, verdict.access.access_pdu, dev_spec.access_pdu);
    }

    return ctx.finish();
}
