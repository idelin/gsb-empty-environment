#include "mioty/fragment.hpp"

namespace mioty {

bool fragmentIsValid(const Fragment& fragment) {
    if (fragment.total == 0 || fragment.total > MAX_FRAGMENTS) return false;
    if (fragment.index >= fragment.total) return false;
    if (fragment.data.size() > MAX_FRAGMENT_DATA) return false;
    return true;
}

Error encodeFragment(const Fragment& fragment, Bytes& output) {
    if (fragment.total == 0 || fragment.total > MAX_FRAGMENTS) {
        return Error::FragmentTotalInvalid;
    }
    if (fragment.index >= fragment.total) return Error::FragmentIndexOutOfRange;
    if (fragment.data.size() > MAX_FRAGMENT_DATA || fragment.data.size() > 0xFFFFu) {
        return Error::FragmentLengthMismatch;
    }

    output.clear();
    output.reserve(6 + fragment.data.size());
    output.push_back(static_cast<std::uint8_t>((fragment.telegramId >> 8) & 0xFFu));
    output.push_back(static_cast<std::uint8_t>(fragment.telegramId & 0xFFu));
    output.push_back(fragment.total);
    output.push_back(fragment.index);
    output.push_back(0);
    output.push_back(0);
    storeBe16(output.data() + 4, static_cast<std::uint16_t>(fragment.data.size()));
    output.insert(output.end(), fragment.data.begin(), fragment.data.end());
    return Error::Ok;
}

Result<Fragment> decodeFragment(const Bytes& plaintext) {
    if (plaintext.size() < 6) return Result<Fragment>(Error::FragmentLengthMismatch);

    Fragment fragment;
    fragment.telegramId = loadBe16(plaintext.data());
    fragment.total = plaintext[2];
    fragment.index = plaintext[3];
    const std::uint16_t dataLength = loadBe16(plaintext.data() + 4);

    if (static_cast<std::size_t>(dataLength) + 6 != plaintext.size()) {
        return Result<Fragment>(Error::FragmentLengthMismatch);
    }
    if (fragment.total == 0 || fragment.total > MAX_FRAGMENTS) {
        return Result<Fragment>(Error::FragmentTotalInvalid);
    }
    if (fragment.index >= fragment.total) {
        return Result<Fragment>(Error::FragmentIndexOutOfRange);
    }
    if (dataLength > MAX_FRAGMENT_DATA) {
        return Result<Fragment>(Error::FragmentLengthMismatch);
    }

    fragment.data.assign(plaintext.begin() + 6, plaintext.end());
    return fragment;
}

} // namespace mioty
