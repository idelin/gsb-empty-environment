#include "test_crypto.hpp"
#include "test_framework.hpp"

namespace eapaka_test {

using namespace eapaka;

void run_sqn_tests(TestRunner& runner) {
    {
        const std::uint64_t sqn = compose_sqn(5, 3);
        TEST_CHECK_EQ(runner, sqn, static_cast<std::uint64_t>((5ULL << 5) | 3));
        const SqnComponents components = split_sqn(sqn);
        TEST_CHECK_EQ(runner, components.seq, 5ULL);
        TEST_CHECK_EQ(runner, components.ind, static_cast<std::uint8_t>(3));

        const Byte encoded[6] = {0x00, 0x00, 0x00, 0x00, 0x01, 0x23};
        const SqnComponents parsed = parse_sqn_bytes(ByteView{encoded, 6});
        TEST_CHECK_EQ(runner, parsed.sqn48, 291ULL);
        TEST_CHECK_EQ(runner, parsed.seq, 9ULL);
        TEST_CHECK_EQ(runner, parsed.ind, static_cast<std::uint8_t>(3));
    }

    {
        SqnWindow window(5, 10);
        window.set_last_seq(0, 10);

        const SqnComponents next = split_sqn(compose_sqn(11, 0));
        TEST_CHECK_STATUS(runner, window.check(next));
        TEST_CHECK_STATUS(runner, window.check_and_advance(next));
        TEST_CHECK_EQ(runner, window.last_seq(0), 11ULL);

        const SqnComponents replay = split_sqn(compose_sqn(11, 0));
        Status replay_status = window.check(replay);
        TEST_CHECK_EQ(runner, replay_status.code, Error::SqnReplay);

        const SqnComponents exact_delta = split_sqn(compose_sqn(21, 0));
        TEST_CHECK_STATUS(runner, window.check(exact_delta));

        const SqnComponents too_far = split_sqn(compose_sqn(22, 0));
        Status jump_status = window.check(too_far);
        TEST_CHECK_EQ(runner, jump_status.code, Error::SqnJumpTooLarge);

        const SqnComponents other_ind = split_sqn(compose_sqn(1, 1));
        TEST_CHECK_STATUS(runner, window.check(other_ind));
    }

    {
        ResyncBudget budget(2);
        TEST_CHECK(runner, budget.consume());
        TEST_CHECK(runner, budget.consume());
        TEST_CHECK(!budget.consume());
        TEST_CHECK_EQ(runner, budget.used(), 2U);
        TEST_CHECK(runner, budget.exhausted());
        budget.reset();
        TEST_CHECK(!budget.exhausted());
        TEST_CHECK(runner, budget.consume());
    }

    {
        const FixedBytes<6> ak{0x55, 0x55, 0x55, 0x55, 0x55, 0x55};
        const SqnComponents local = split_sqn(compose_sqn(7, 2));
        Bytes concealed_prefix = conceal_sqn_for_auts(local, ByteView{ak});
        TEST_CHECK_EQ(runner, concealed_prefix.size(), 6U);

        Bytes auts = concealed_prefix;
        auts.insert(auts.end(), 8, static_cast<Byte>(0x11));
        SqnComponents recovered;
        TEST_CHECK_STATUS(runner, recover_sqn_from_auts(ByteView{auts}, ByteView{ak},
                                                         recovered));
        TEST_CHECK_EQ(runner, recovered.seq, local.seq);
        TEST_CHECK_EQ(runner, recovered.ind, local.ind);
    }
}

}  // namespace eapaka_test
