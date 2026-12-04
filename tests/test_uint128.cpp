#include "test_framework.hpp"
#include "wapi/uint128.hpp"

using namespace wapi;

WAPI_TEST(u128_big_endian_roundtrip_with_high_bit) {
    const U128 value(0x8000000000000001ull, 0x0203040506070809ull);
    uint8_t bytes[16];
    value.toBytesBe(bytes);
    CHECK(bytes[0] == 0x80);
    CHECK(bytes[7] == 0x01);
    CHECK(bytes[8] == 0x02);
    CHECK(bytes[15] == 0x09);

    const U128 restored = U128::fromBytesBe(bytes);
    CHECK(restored == value);
}

WAPI_TEST(u128_ordering_and_step) {
    CHECK(U128(0, 0) < U128(0, 1));
    CHECK(U128(0, 0xFFFFFFFFFFFFFFFFull) < U128(1, 0));
    U128 carry(0, 0xFFFFFFFFFFFFFFFFull);
    carry += 1;
    CHECK(carry == U128(1, 0));

    U128 even(0, 0);
    CHECK(even.leastSignificantBit() == 0);
    U128 odd = even + 1;
    CHECK(odd.leastSignificantBit() == 1);
}
