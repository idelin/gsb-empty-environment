#include "mesh_scenario.hpp"
#include "test_framework.hpp"

using namespace gsb::mesh;
using namespace gsb::mesh::test_support;

int run_network_transport_tests() {
    TestContext ctx("network-transport");
    const AesEcbCallback aes = test_aes_callback();
    MeshTestKeys keys = make_mesh_test_keys(aes);

    {
        SinglePacketSpec spec;
        spec.sequence = 0x000123u;
        BuiltSinglePacket built = build_unsegmented_packet(aes, keys, spec);
        GSB_CHECK_EQ(ctx, built.pdu.empty(), false);
        GSB_CHECK_EQ(ctx, built.pdu[0] & 0x7Fu, keys.net_a_material.nid);

        IvWindowPolicy policy;
        policy.current_iv_index = spec.iv_index;
        NetworkPduInfo info;
        MeshStatus status = decode_network_pdu(
            aes, ByteSpan(built.pdu), keys.net_a_material, policy, info);
        GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, info.ivi, static_cast<Byte>(spec.iv_index & 1u));
        GSB_CHECK_EQ(ctx, info.nid, keys.net_a_material.nid);
        GSB_CHECK_EQ(ctx, info.ctl, false);
        GSB_CHECK_EQ(ctx, info.ttl, spec.ttl);
        GSB_CHECK_EQ(ctx, info.sequence, spec.sequence);
        GSB_CHECK_EQ(ctx, info.source, spec.source);
        GSB_CHECK_EQ(ctx, info.destination, spec.destination);
        GSB_CHECK_EQ(ctx, info.iv_index, spec.iv_index);
        GSB_CHECK_EQ(ctx, info.net_mic_length, 4u);
        GSB_CHECK(ctx, info.transport_pdu.size() >= 6);
        GSB_CHECK_EQ(ctx, info.transport_pdu[0],
                     static_cast<Byte>(0x40u | keys.app_a_aid));
    }

    {
        SinglePacketSpec spec;
        spec.ctl = true;
        spec.sequence = 0x000456u;
        BuiltSinglePacket built = build_unsegmented_packet(aes, keys, spec);
        NetworkPduInfo info;
        IvWindowPolicy policy{spec.iv_index, false};
        MeshStatus status = decode_network_pdu(
            aes, ByteSpan(built.pdu), keys.net_a_material, policy, info);
        GSB_CHECK_EQ(ctx, status, MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, info.ctl, true);
        GSB_CHECK_EQ(ctx, info.net_mic_length, 8u);
        GSB_CHECK_EQ(ctx, info.net_mic.size(), 8u);
    }

    {
        SinglePacketSpec spec;
        BuiltSinglePacket built = build_unsegmented_packet(aes, keys, spec);
        Bytes tampered = built.pdu;
        tampered.back() ^= 0x01u;
        NetworkPduInfo info;
        IvWindowPolicy policy{spec.iv_index, false};
        MeshStatus status = decode_network_pdu(
            aes, ByteSpan(tampered), keys.net_a_material, policy, info);
        GSB_CHECK_EQ(ctx, status, MeshStatus::NetMicMismatch);
    }

    {
        IvWindowPolicy closed{0x1001u, false};
        IvWindowPolicy open{0x1001u, true};
        SinglePacketSpec old_iv;
        old_iv.iv_index = 0x1000u;
        old_iv.sequence = 0x000010u;
        BuiltSinglePacket built = build_unsegmented_packet(aes, keys, old_iv);

        NetworkPduInfo closed_info;
        GSB_CHECK_EQ(ctx,
                     decode_network_pdu(aes, ByteSpan(built.pdu),
                                        keys.net_a_material, closed, closed_info),
                     MeshStatus::IvIndexOutOfWindow);

        NetworkPduInfo open_info;
        GSB_CHECK_EQ(ctx,
                     decode_network_pdu(aes, ByteSpan(built.pdu),
                                        keys.net_a_material, open, open_info),
                     MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, open_info.iv_index, 0x1000u);
        GSB_CHECK_EQ(ctx, open_info.previous_iv_era, true);

        IvWindowPolicy underflow{0x00000000u, true};
        SinglePacketSpec impossible_old;
        impossible_old.iv_index = 0x00000001u;
        impossible_old.sequence = 0x000001u;
        BuiltSinglePacket underflow_packet =
            build_unsegmented_packet(aes, keys, impossible_old);
        NetworkPduInfo underflow_info;
        GSB_CHECK_EQ(ctx,
                     decode_network_pdu(aes, ByteSpan(underflow_packet.pdu),
                                        keys.net_a_material, underflow,
                                        underflow_info),
                     MeshStatus::IvIndexOutOfWindow);
    }

    {
        Bytes header = make_segment_transport_header(true, 0x2A, true, 0x1849,
                                                     2, 5);
        GSB_CHECK_EQ(ctx, to_hex(ByteSpan(header)), std::string("eae12445"));
        Bytes header_with_payload = header;
        header_with_payload.push_back(0x00u);
        TransportHeader parsed;
        GSB_CHECK_EQ(ctx, parse_transport_pdu(header_with_payload, parsed),
                     MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, parsed.segmented, true);
        GSB_CHECK_EQ(ctx, parsed.application_key, true);
        GSB_CHECK_EQ(ctx, parsed.aid, 0x2A);
        GSB_CHECK_EQ(ctx, parsed.szmic, true);
        GSB_CHECK_EQ(ctx, parsed.seq_zero, 0x1849);
        GSB_CHECK_EQ(ctx, parsed.segment_offset, 2);
        GSB_CHECK_EQ(ctx, parsed.segment_last, 5);
        GSB_CHECK_EQ(ctx, parsed.trans_mic_length, 8u);

        Bytes bad_order = make_segment_transport_header(true, 1, false, 0x123,
                                                       6, 2);
        TransportHeader bad_header;
        GSB_CHECK_EQ(ctx, parse_transport_pdu(bad_order, bad_header),
                     MeshStatus::SegmentOffsetOutOfRange);

        Bytes bad_aid{0x05};
        TransportHeader device_bad_aid;
        GSB_CHECK_EQ(ctx, parse_transport_pdu(bad_aid, device_bad_aid),
                     MeshStatus::InvalidAid);
    }

    {
        SegmentReassembler reassembler;
        SegmentTransactionKey key{0x1201, 0x0002, true, keys.app_a_aid, 0x0123};

        Bytes p0 = make_segment_transport_header(true, keys.app_a_aid, false,
                                                 0x0123, 0, 1);
        p0.insert(p0.end(), {'A', 'A', 'A', 'A'});
        TransportHeader h0;
        GSB_CHECK_EQ(ctx, parse_transport_pdu(p0, h0), MeshStatus::Ok);

        Bytes assembled;
        GSB_CHECK_EQ(ctx, reassembler.ingest(key, h0, h0.payload, assembled),
                     MeshStatus::SegmentIncomplete);
        GSB_CHECK_EQ(ctx, reassembler.ingest(key, h0, h0.payload, assembled),
                     MeshStatus::SegmentIncomplete);

        Bytes p1 = make_segment_transport_header(true, keys.app_a_aid, false,
                                                 0x0123, 1, 1);
        p1.insert(p1.end(), {'B', 'B', 'B', 'B'});
        TransportHeader h1;
        GSB_CHECK_EQ(ctx, parse_transport_pdu(p1, h1), MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, reassembler.ingest(key, h1, h1.payload, assembled),
                     MeshStatus::Ok);
        GSB_CHECK_EQ(ctx, to_hex(ByteSpan(assembled)),
                     std::string("4141414142424242"));

        SegmentReassembler conflicted;
        GSB_CHECK_EQ(ctx, conflicted.ingest(key, h0, h0.payload, assembled),
                     MeshStatus::SegmentIncomplete);
        Bytes altered_chunk{'C', 'C', 'C', 'C'};
        GSB_CHECK_EQ(ctx, conflicted.ingest(key, h0, ByteSpan(altered_chunk),
                                             assembled),
                     MeshStatus::SegmentConflict);

        Bytes different_total = make_segment_transport_header(
            true, keys.app_a_aid, false, 0x0123, 1, 2);
        different_total.insert(different_total.end(), {'X'});
        TransportHeader h_different_total;
        GSB_CHECK_EQ(ctx,
                     parse_transport_pdu(different_total, h_different_total),
                     MeshStatus::Ok);
        GSB_CHECK_EQ(ctx,
                     conflicted.ingest(key, h_different_total,
                                        h_different_total.payload, assembled),
                     MeshStatus::SegmentConflict);
    }

    return ctx.finish();
}
