#include <algorithm>
#include <random>
#include <vector>

#include "mcbin/session.h"
#include "test_util.h"

using namespace mcbin;
using namespace mctest;

namespace {

std::vector<mctest::Response> run_once(Session& session,
                                       const std::vector<uint8_t>& bytes) {
    session.feed(bytes);
    session.pump();
    return mctest::parse_all(session.drain_output());
}

void append(std::vector<uint8_t>& dst, const std::vector<uint8_t>& frame) {
    dst.insert(dst.end(), frame.begin(), frame.end());
}

void test_quiet_pipeline_with_noop_fence() {
    ManualClock clock(0);
    Store store(clock);
    Session session(store);

    std::vector<uint8_t> pipe;
    append(pipe, mctest::make_store(Opcode::SetQ, "a", "1", 0, 0, 0, 101));
    append(pipe, mctest::make_store(Opcode::SetQ, "b", "2", 0, 0, 0, 102));
    append(pipe, mctest::make_store(Opcode::AddQ, "a", "x", 0, 0, 0, 103));
    append(pipe, mctest::make_simple(Opcode::GetQ, "b", 0, 104));
    append(pipe, mctest::make_simple(Opcode::GetQ, "missing", 0, 105));
    append(pipe, make_noop(106));

    auto responses = run_once(session, pipe);
    CHECK_EQ(responses.size(), 3u);
    CHECK(responses[0].status == Status::KeyExists);
    CHECK_EQ(responses[0].opaque, 103u);
    CHECK(responses[0].opcode == Opcode::AddQ);
    CHECK(responses[1].opcode == Opcode::GetQ);
    CHECK(responses[1].status == Status::NoError);
    CHECK_EQ(responses[1].opaque, 104u);
    CHECK(responses[1].value == "2");
    CHECK(responses[2].opcode == Opcode::Noop);
    CHECK_EQ(responses[2].opaque, 106u);
    CHECK(responses[0].opaque < responses[1].opaque);
    CHECK(responses[1].opaque < responses[2].opaque);
}

void test_getk_echoes_key_get_does_not() {
    ManualClock clock(0);
    Store store(clock);
    Session session(store);
    std::vector<uint8_t> pipe;
    append(pipe, mctest::make_store(Opcode::Set, "mykey", "myval", 9, 0, 0, 1));
    append(pipe, mctest::make_simple(Opcode::Get, "mykey", 0, 2));
    append(pipe, mctest::make_simple(Opcode::GetK, "mykey", 0, 3));
    append(pipe, mctest::make_simple(Opcode::GetKQ, "mykey", 0, 4));
    append(pipe, make_noop(5));
    auto responses = run_once(session, pipe);
    // Get/GetK/GetKQ all respond on hit; only GetQ stays quiet.
    CHECK_EQ(responses.size(), 5u);
    CHECK(responses[0].opcode == Opcode::Set);
    CHECK(responses[1].key.empty());
    CHECK(responses[1].opcode == Opcode::Get);
    CHECK(responses[2].key == "mykey");
    CHECK(responses[2].opcode == Opcode::GetK);
    CHECK(responses[3].key == "mykey");
    CHECK(responses[3].opcode == Opcode::GetKQ);
    CHECK(responses[4].opcode == Opcode::Noop);
    CHECK_EQ(responses[1].extras.size(), 4u);
    CHECK_EQ(read_be32(reinterpret_cast<const uint8_t*>(responses[1].extras.data())),
             9u);
}

void test_full_mutation_surface() {
    ManualClock clock(0);
    Store store(clock);
    Session session(store);
    std::vector<uint8_t> pipe;
    append(pipe, mctest::make_store(Opcode::Set, "k", "base", 0, 0, 0, 10));
    std::vector<uint8_t> append_frame;
    encode_request(append_frame, Opcode::Append, "k", {}, "+tail", 0, 11);
    std::vector<uint8_t> prepend_frame;
    encode_request(prepend_frame, Opcode::Prepend, "k", {}, "head-", 0, 12);
    append(pipe, append_frame);
    append(pipe, prepend_frame);
    append(pipe, mctest::make_simple(Opcode::Delete, "k", 0, 13));
    append(pipe, mctest::make_simple(Opcode::Delete, "k", 0, 14));
    auto responses = run_once(session, pipe);
    CHECK_EQ(responses.size(), 5u);
    for (std::size_t i = 0; i + 1 < responses.size(); ++i) {
        CHECK(responses[i].status == Status::NoError);
    }
    CHECK(responses[4].status == Status::KeyNotFound);
    CHECK(responses[0].cas != 0);
    CHECK(responses[1].cas > responses[0].cas);
    CHECK(responses[2].cas > responses[1].cas);

    std::vector<uint8_t> pipe2;
    append(pipe2, mctest::make_store(Opcode::Set, "k2", "base", 0, 0, 0, 20));
    std::vector<uint8_t> ap;
    encode_request(ap, Opcode::AppendQ, "k2", {}, "+tail", 0, 21);
    std::vector<uint8_t> pp;
    encode_request(pp, Opcode::PrependQ, "k2", {}, "head-", 0, 22);
    append(pipe2, ap);
    append(pipe2, pp);
    append(pipe2, mctest::make_simple(Opcode::Get, "k2", 0, 23));
    auto r2 = run_once(session, pipe2);
    CHECK_EQ(r2.size(), 2u);
    CHECK(r2[1].value == "head-base+tail");
}

void test_arith_quiet_and_status_mapping() {
    ManualClock clock(0);
    Store store(clock);
    Session session(store);
    std::vector<uint8_t> pipe;
    append(pipe, mctest::make_arith(Opcode::Increment, "ctr", 5, 100, 0, 0, 30));
    append(pipe, mctest::make_arith(Opcode::IncrementQ, "ctr", 10, 0, 0, 0, 31));
    append(pipe, mctest::make_arith(Opcode::DecrementQ, "ctr", 7, 0, 0, 0, 32));
    append(pipe, make_noop(33));
    auto responses = run_once(session, pipe);
    CHECK_EQ(responses.size(), 2u);
    CHECK(responses[0].opcode == Opcode::Increment);
    CHECK_EQ(responses[0].value.size(), 8u);
    CHECK_EQ(read_be64(reinterpret_cast<const uint8_t*>(responses[0].value.data())),
             100u);
    CHECK(responses[1].opcode == Opcode::Noop);

    std::vector<uint8_t> pipe2;
    append(pipe2, mctest::make_store(Opcode::Set, "txt", "hello", 0, 0, 0, 40));
    append(pipe2, mctest::make_arith(Opcode::IncrementQ, "txt", 1, 0, 0, 0, 41));
    auto r2 = run_once(session, pipe2);
    CHECK_EQ(r2.size(), 2u);
    CHECK(r2[1].status == Status::NonNumericValue);
    CHECK_EQ(r2[1].opaque, 41u);
}

void test_cas_conflict_maps_to_key_exists_on_wire() {
    ManualClock clock(0);
    Store store(clock);
    Session session(store);
    std::vector<uint8_t> pipe;
    append(pipe, mctest::make_store(Opcode::Set, "doc", "a", 0, 0, 0, 50));
    append(pipe, mctest::make_store(Opcode::Set, "doc", "b", 0, 0, 12345, 51));
    append(pipe, mctest::make_simple(Opcode::DeleteQ, "doc", 999, 52));
    append(pipe, make_noop(53));
    auto responses = run_once(session, pipe);
    // Set response, quiet Set conflict error, quiet Delete conflict error;
    // the Noop fence makes four frames in strict request order.
    CHECK_EQ(responses.size(), 4u);
    CHECK(responses[0].status == Status::NoError);
    CHECK(responses[1].status == Status::KeyExists);
    CHECK_EQ(responses[1].opaque, 51u);
    CHECK(responses[2].status == Status::KeyExists);
    CHECK_EQ(responses[2].opaque, 52u);
    CHECK(responses[3].opcode == Opcode::Noop);
    CHECK_EQ(responses[3].opaque, 53u);
}

void test_touch_gat_flush_version_quit() {
    ManualClock clock(0);
    Store store(clock);
    Session session(store);
    std::vector<uint8_t> pipe;
    append(pipe, mctest::make_store(Opcode::Set, "k", "v", 0, 10, 0, 60));
    append(pipe, mctest::make_gat(Opcode::Touch, "k", 100, 61));
    append(pipe, mctest::make_gat(Opcode::GAT, "k", 200, 62));
    append(pipe, mctest::make_gat(Opcode::GATQ, "k", 300, 63));
    std::vector<uint8_t> version;
    encode_request(version, Opcode::Version, {}, {}, {}, 0, 64);
    append(pipe, version);
    std::vector<uint8_t> flush;
    encode_request(flush, Opcode::Flush, {}, {}, {}, 0, 65);
    append(pipe, flush);
    append(pipe, mctest::make_simple(Opcode::Get, "k", 0, 66));
    auto responses = run_once(session, pipe);
    CHECK_EQ(responses.size(), 7u);
    CHECK(responses[1].status == Status::NoError);
    CHECK(responses[2].value == "v");
    CHECK(responses[3].value == "v");
    CHECK(responses[4].opcode == Opcode::Version);
    CHECK(responses[4].value == session.server_version);
    CHECK(responses[5].opcode == Opcode::Flush);
    CHECK(responses[6].status == Status::KeyNotFound);

    std::vector<uint8_t> pipe2;
    append(pipe2, mctest::make_gat(Opcode::GATQ, "ghost", 10, 70));
    std::vector<uint8_t> unknown;
    encode_request(unknown, static_cast<Opcode>(0x7F), "x", {}, {}, 0, 71);
    append(pipe2, unknown);
    auto r2 = run_once(session, pipe2);
    CHECK_EQ(r2.size(), 1u);
    CHECK(r2[0].status == Status::UnknownCommand);
    CHECK_EQ(r2[0].opaque, 71u);

    std::vector<uint8_t> quit;
    encode_request(quit, Opcode::Quit, {}, {}, {}, 0, 80);
    session.feed(quit);
    CHECK_EQ(session.pump(), 1u);
    CHECK(session.close_requested());
}

void test_invalid_arguments_and_protocol_error() {
    ManualClock clock(0);
    Store store(clock);
    Session session(store);

    std::vector<uint8_t> bad_set;
    encode_request(bad_set, Opcode::Set, "k", {}, "v", 0, 90);
    auto responses = run_once(session, bad_set);
    CHECK_EQ(responses.size(), 1u);
    CHECK(responses[0].status == Status::InvalidArguments);
    CHECK_EQ(responses[0].opaque, 90u);
    CHECK(!session.protocol_error());

    std::vector<uint8_t> junk(24, 0);
    junk[0] = 0x01;
    session.feed(junk);
    session.pump();
    CHECK(session.protocol_error());
}

// Mixed quiet/noisy pipeline over random byte chunking must reproduce the
// single-shot reference response stream exactly (order, opaque and status).
void test_pipeline_fragmentation_stress() {
    ManualClock clock(0);
    Store reference_store(clock);
    Session reference(reference_store);

    std::vector<uint8_t> pipe;
    uint32_t opaque = 1000;
    for (int round = 0; round < 25; ++round) {
        std::string key = "key-" + std::to_string(round % 7);
        append(pipe, mctest::make_store((round & 1) ? Opcode::SetQ : Opcode::Set,
                                        key, "value-" + std::to_string(round),
                                        round, round * 3, 0, opaque++));
        if (round % 3 == 0) {
            append(pipe, mctest::make_simple(Opcode::GetQ, key, 0, opaque++));
        } else {
            append(pipe, mctest::make_simple(Opcode::Get, key, 0, opaque++));
        }
        if (round % 4 == 1) {
            append(pipe, mctest::make_arith(Opcode::IncrementQ, "c0", 1, 0, 0, 0,
                                            opaque++));
        }
        if (round % 5 == 2) {
            append(pipe, mctest::make_simple(Opcode::DeleteQ,
                                             "gone-" + std::to_string(round), 0,
                                             opaque++));
        }
        if (round % 6 == 5) {
            append(pipe, make_noop(opaque++));
        }
    }
    append(pipe, make_noop(opaque++));

    auto expected = run_once(reference, pipe);

    std::mt19937 rng(7);
    ManualClock clock2(0);
    Store fragmented_store(clock2);
    Session fragmented(fragmented_store);
    std::size_t pos = 0;
    while (pos < pipe.size()) {
        std::size_t chunk = 1 + rng() % 17;
        chunk = std::min(chunk, pipe.size() - pos);
        fragmented.feed(pipe.data() + pos, chunk);
        fragmented.pump();
        pos += chunk;
    }
    auto actual = mctest::parse_all(fragmented.drain_output());

    CHECK_EQ(actual.size(), expected.size());
    const std::size_t common = std::min(actual.size(), expected.size());
    for (std::size_t i = 0; i < common; ++i) {
        CHECK_EQ(actual[i].opaque, expected[i].opaque);
        CHECK(actual[i].status == expected[i].status);
        CHECK(actual[i].opcode == expected[i].opcode);
        CHECK(actual[i].value == expected[i].value);
    }
    CHECK(!fragmented.protocol_error());
}

} // namespace

int main() {
    test_quiet_pipeline_with_noop_fence();
    test_getk_echoes_key_get_does_not();
    test_full_mutation_surface();
    test_arith_quiet_and_status_mapping();
    test_cas_conflict_maps_to_key_exists_on_wire();
    test_touch_gat_flush_version_quit();
    test_invalid_arguments_and_protocol_error();
    test_pipeline_fragmentation_stress();
    return mctest::report("session");
}
