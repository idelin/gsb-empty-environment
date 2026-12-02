#include "spdmv_test.hpp"

#include "mock_device.hpp"

using namespace spdmv;
using namespace spdmv_test;

namespace {

void checkFullHandshake(const Suite& suite) {
    HandshakeFlow flow(suite);
    CHECK_STATUS_OK(flow.stepVca());
    CHECK_EQ(flow.verifier_.phase(), Phase::AlgorithmsReceived);
    CHECK_EQ(flow.verifier_.negotiatedVersion(), SPDM_VER_1_2);
    CHECK_EQ(flow.verifier_.activeHashAlgo(), suite.hash);

    CHECK_STATUS_OK(flow.stepMeasurements());
    CHECK_EQ(flow.verifier_.phase(), Phase::MeasurementsReceived);
    CHECK_EQ(flow.verifier_.measurements().blocks.size(), 2u);

    CHECK_STATUS_OK(flow.stepKeyExchange());
    CHECK_EQ(flow.verifier_.phase(), Phase::KeyExchangeRspReceived);
    CHECK_EQ(flow.verifier_.keyExchangeRsp().dheData.size(), suite.dheSize);

    CHECK_STATUS_OK(flow.stepFinish());
    CHECK_TRUE(flow.verifier_.established());

    CHECK_EQ(flow.verifier_.vcaHash().size(), suite.hashSize);
    CHECK_EQ(flow.verifier_.l1Hash().size(), suite.hashSize);
    CHECK_EQ(flow.verifier_.l2Hash().size(), suite.hashSize);
    Bytes th1, th2;
    CHECK_STATUS_OK(flow.verifier_.th1Hash(th1));
    CHECK_STATUS_OK(flow.verifier_.th2Hash(th2));
    CHECK_EQ(th1.size(), suite.hashSize);
    CHECK_EQ(th2.size(), suite.hashSize);
    CHECK_FALSE(constantTimeEqual(th1.data(), th2.data(), suite.hashSize));

    // The mock's independent transcript assembly reaches the same TH1.
    Bytes mockTh1;
    CHECK_STATUS_OK(flow.mock_.transcript().thDigest(SPDM_VER_1_2, TH_STAGE_1,
                                                     mockTh1));
    CHECK_TRUE(constantTimeEqual(th1.data(), mockTh1.data(), suite.hashSize));
}

}  // namespace

SPDMV_TEST(handshake_full_legal_sha256_ecdsap256) {
    checkFullHandshake(sha256Suite());
}

SPDMV_TEST(handshake_full_legal_sha384_ecdsap384) {
    checkFullHandshake(sha384Suite());
}

SPDMV_TEST(handshake_measurement_block_tamper_invalidates_signature) {
    Suite suite = sha256Suite();
    HandshakeFlow generator(suite);
    CHECK_STATUS_OK(generator.stepVca());
    Bytes goodRsp;
    CHECK_STATUS_OK(generator.stepMeasurements(&goodRsp));

    Bytes bad = goodRsp;
    bad[MEAS_MSG_PREFIX_SIZE + 18] ^= 0xFF;  // inside second block value

    HandshakeFlow victim(suite);
    CHECK_STATUS_OK(victim.stepVca());
    Bytes nonce = fixedNonce(0x01);
    CHECK_STATUS_OK(victim.verifier_.buildGetMeasurements(
        MEAS_ATTR_SIGNATURE_REQUESTED, MEASUREMENT_INDEX_ALL, nonce.data(),
        victim.request_));
    Status st = victim.verifier_.handleMeasurements(bad);
    CHECK_ERROR_CODE(st, SignatureInvalid);
    CHECK_EQ(victim.verifier_.phase(), Phase::AwaitingMeasurements);
}

SPDMV_TEST(handshake_measurement_signature_byte_tamper_rejected) {
    Suite suite = sha256Suite();
    HandshakeFlow victim(suite);
    CHECK_STATUS_OK(victim.stepVca());
    Bytes nonce = fixedNonce(0x01);
    CHECK_STATUS_OK(victim.verifier_.buildGetMeasurements(
        MEAS_ATTR_SIGNATURE_REQUESTED, MEASUREMENT_INDEX_ALL, nonce.data(),
        victim.request_));
    Bytes good = victim.mock_.measurementsResponse(victim.request_);
    Bytes bad = good;
    bad.back() ^= 0x01;  // flip last signature byte
    Status st = victim.verifier_.handleMeasurements(bad);
    CHECK_ERROR_CODE(st, SignatureInvalid);
}

SPDMV_TEST(handshake_measurement_length_overflow_rejected_in_flow) {
    Suite suite = sha256Suite();
    HandshakeFlow victim(suite);
    CHECK_STATUS_OK(victim.stepVca());
    Bytes nonce = fixedNonce(0x01);
    CHECK_STATUS_OK(victim.verifier_.buildGetMeasurements(
        MEAS_ATTR_SIGNATURE_REQUESTED, MEASUREMENT_INDEX_ALL, nonce.data(),
        victim.request_));

    Bytes record;
    appendByte(record, DMTF_MEASUREMENT_SPECIFICATION);
    appendByte(record, 0);
    appendLe24(record, 4096);  // declared size far beyond bytes present
    appendBytes(record, Bytes(8, 0xAA));
    Bytes malicious =
        buildMeasurementsResponse(SPDM_VER_1_2, 1, record, Bytes(64, 0));
    Status st = victim.verifier_.handleMeasurements(malicious);
    CHECK_ERROR_CODE(st, MeasurementBlockOverflow);
}

SPDMV_TEST(handshake_kex_summary_mismatch_rejected) {
    Suite suite = sha256Suite();
    HandshakeFlow generator(suite);
    CHECK_STATUS_OK(generator.stepVca());
    CHECK_STATUS_OK(generator.stepMeasurements());
    Bytes kexRsp;
    CHECK_STATUS_OK(generator.stepKeyExchange(&kexRsp));

    HandshakeFlow victim(suite);
    CHECK_STATUS_OK(victim.stepVca());
    CHECK_STATUS_OK(victim.stepMeasurements());
    CHECK_STATUS_OK(victim.buildKeyExchangeRequest());

    Bytes corrupted = kexRsp;
    corrupted[SPDM_HEADER_SIZE + NONCE_SIZE + 4] ^= 0xFF;  // summary byte
    Status st = victim.verifier_.handleKeyExchangeRsp(corrupted);
    CHECK_ERROR_CODE(st, TranscriptOrder);
    CHECK_EQ(victim.verifier_.phase(), Phase::AwaitingKeyExchange);
}

SPDMV_TEST(handshake_kex_signature_tamper_rejected) {
    Suite suite = sha384Suite();
    HandshakeFlow victim(suite);
    CHECK_STATUS_OK(victim.stepVca());
    CHECK_STATUS_OK(victim.stepMeasurements());
    CHECK_STATUS_OK(victim.buildKeyExchangeRequest());
    Bytes good = victim.mock_.keyExchangeResponse(victim.request_);
    Bytes bad = good;
    bad.back() ^= 0x01;  // flip responder signature byte
    Status st = victim.verifier_.handleKeyExchangeRsp(bad);
    CHECK_ERROR_CODE(st, SignatureInvalid);
}

SPDMV_TEST(handshake_finish_mac_tamper_rejected) {
    Suite suite = sha256Suite();
    HandshakeFlow generator(suite);
    CHECK_STATUS_OK(generator.stepVca());
    CHECK_STATUS_OK(generator.stepMeasurements());
    CHECK_STATUS_OK(generator.stepKeyExchange());
    Bytes finishRsp;
    CHECK_STATUS_OK(generator.stepFinish(&finishRsp));
    CHECK_TRUE(generator.verifier_.established());

    HandshakeFlow victim(suite);
    CHECK_STATUS_OK(victim.stepVca());
    CHECK_STATUS_OK(victim.stepMeasurements());
    CHECK_STATUS_OK(victim.stepKeyExchange());
    CHECK_STATUS_OK(victim.buildFinishRequest());

    Bytes bad = finishRsp;
    bad.back() ^= 0x01;  // flip FINISH_RSP HMAC byte
    Status st = victim.verifier_.handleFinishRsp(bad);
    CHECK_ERROR_CODE(st, MacInvalid);
    CHECK_FALSE(victim.verifier_.established());
}

SPDMV_TEST(handshake_without_signature_verifier_rejects_measurement) {
    HandshakeFlow flow(sha256Suite(), /*withProofs=*/false);
    CHECK_STATUS_OK(flow.stepVca());
    Status st = flow.stepMeasurements();
    CHECK_ERROR_CODE(st, CallbackMissing);
}

namespace {

// Caller-injected incremental HashApi backed by the public Sha2Context API,
// with call counters to prove the verifier drives callbacks end-to-end.
int g_injectedUpdateCalls = 0;
int g_injectedFinalCalls = 0;

void* injectedHashCreate(HashAlgo algo) {
    auto* ctx = new Sha2Context();
    sha2Init(ctx, algo == HashAlgo::Sha256 ? 256 : 384);
    return ctx;
}
void injectedHashDestroy(void* ctx) { delete static_cast<Sha2Context*>(ctx); }
void injectedHashInit(void* ctx, HashAlgo algo) {
    sha2Init(static_cast<Sha2Context*>(ctx),
             algo == HashAlgo::Sha256 ? 256 : 384);
}
void injectedHashUpdate(void* ctx, const uint8_t* data, size_t length) {
    ++g_injectedUpdateCalls;
    sha2Update(static_cast<Sha2Context*>(ctx), data, length);
}
void injectedHashFinal(void* ctx, uint8_t* out) {
    ++g_injectedFinalCalls;
    sha2Final(static_cast<Sha2Context*>(ctx), out);
}

HashApi makeCountingHashApi() {
    HashApi api;
    api.create = injectedHashCreate;
    api.destroy = injectedHashDestroy;
    api.init = injectedHashInit;
    api.update = injectedHashUpdate;
    api.finalize = injectedHashFinal;
    return api;
}

}  // namespace

SPDMV_TEST(handshake_caller_injected_hash_api_drives_transcript) {
    g_injectedUpdateCalls = 0;
    g_injectedFinalCalls = 0;
    HashApi injected = makeCountingHashApi();

    HandshakeFlow flow(sha256Suite(), /*withProofs=*/true, &injected);
    CHECK_STATUS_OK(flow.stepVca());
    CHECK_STATUS_OK(flow.stepMeasurements());
    CHECK_STATUS_OK(flow.stepKeyExchange());
    CHECK_STATUS_OK(flow.stepFinish());
    CHECK_TRUE(flow.verifier_.established());

    // Recompute every named digest through the injected API as well.
    CHECK_EQ(flow.verifier_.vcaHash().size(), 32u);
    CHECK_EQ(flow.verifier_.l1Hash().size(), 32u);
    CHECK_EQ(flow.verifier_.l2Hash().size(), 32u);
    Bytes th1, th2;
    CHECK_STATUS_OK(flow.verifier_.th1Hash(th1));
    CHECK_STATUS_OK(flow.verifier_.th2Hash(th2));

    CHECK_TRUE(g_injectedUpdateCalls > 20);
    CHECK_TRUE(g_injectedFinalCalls >= 4);
}
