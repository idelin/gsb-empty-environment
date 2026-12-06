#include "test_support.hpp"

#include "p25_security/lfsr.hpp"

namespace p25test {

using namespace p25sec;

void run_lfsr_mi_tests() {
    P25_CHECK_EQ(p25sec::Lfsr64::kDegree, 64);
    P25_CHECK_EQ(p25sec::Lfsr64::kPolynomialLowerMask,
                 0x4000404008008001ULL);
    const auto taps = p25sec::Lfsr64::tap_exponents();
    P25_CHECK_EQ(taps[0], 62);
    P25_CHECK_EQ(taps[1], 46);
    P25_CHECK_EQ(taps[2], 38);
    P25_CHECK_EQ(taps[3], 27);
    P25_CHECK_EQ(taps[4], 15);
    P25_CHECK_EQ(taps[5], 0);

    p25sec::Lfsr64 lfsr(0x0123456789ABCDEFULL);
    P25_CHECK_EQ(lfsr.step(), 0x02468ACF13579BDEULL);
    P25_CHECK_EQ(lfsr.step(), 0x048D159E26AF37BCULL);
    P25_CHECK_EQ(lfsr.step(), 0x091A2B3C4D5E6F78ULL);
    P25_CHECK_EQ(lfsr.step(), 0x123456789ABCDEF0ULL);
    P25_CHECK_EQ(lfsr.step(), 0x2468ACF13579BDE0ULL);
    P25_CHECK_EQ(lfsr.step(), 0x48D159E26AF37BC0ULL);
    P25_CHECK_EQ(lfsr.step(), 0x91A2B3C4D5E6F780ULL);
    P25_CHECK_EQ(lfsr.step(), 0x634527C9A3CD6F01ULL);

    p25sec::Lfsr64 independent(0x5A5A5A5A5A5A5A5AULL);
    for (int step = 0; step < 10000; ++step) {
        P25_CHECK(independent.step() != 0);
    }

    const Mi initial = mi_hex("112233445566778899");
    const Mi next_first = p25sec::roll_mi(initial, 1, p25sec::MiLfsrWindow::First64Bits);
    P25_CHECK_EQ(p25sec::load_be64(next_first.data()),
                 p25sec::Lfsr64::next_state(p25sec::load_be64(initial.data())));
    P25_CHECK_EQ(next_first[8], initial[8]);

    const Mi next_last = p25sec::roll_mi(initial, 1, p25sec::MiLfsrWindow::Last64Bits);
    P25_CHECK_EQ(p25sec::load_be64(next_last.data() + 1),
                 p25sec::Lfsr64::next_state(p25sec::load_be64(initial.data() + 1)));
    P25_CHECK_EQ(next_last[0], initial[0]);

    p25sec::MiRoller roller(initial);
    const Mi rolled_one = roller.advance(1);
    P25_CHECK(rolled_one == next_first);
    const Mi rolled_five = roller.advance(4);
    Mi expected_five = p25sec::roll_mi(initial, 5, p25sec::MiLfsrWindow::First64Bits);
    P25_CHECK(rolled_five == expected_five);
    P25_CHECK_EQ(roller.lfsr_state(), p25sec::load_be64(expected_five.data()));

    const Mi zero{};
    P25_CHECK(p25sec::mi_is_zero(zero));
    P25_CHECK(!p25sec::mi_is_zero(initial));
}

} // namespace p25test
