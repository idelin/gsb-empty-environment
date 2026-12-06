#include "ntag424/sdm.hpp"
#include "ntag424/state_machine.hpp"

#include <chrono>
#include <iostream>
#include <memory>
#include <string>

using namespace ntag424;

namespace {

Bytes hexBytes(const std::string& text) {
    return hexDecode(text);
}

Bytes textBytes(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

std::array<Byte, kCounterSize> counterBytes(std::uint32_t value) {
    return {static_cast<Byte>(value), static_cast<Byte>(value >> 8),
            static_cast<Byte>(value >> 16)};
}

struct VirtualTag {
    Bytes uid = hexBytes("04DE5F1EACC040");
    TagKeys keys{Bytes(kAes128KeySize, 0), Bytes(kAes128KeySize, 0)};
    Bytes padding = hexBytes("DA5CF60941");
    Bytes signedInput =
        textBytes("https://gateway.example/tap?gateway=rf-01");

    SdmTapSubmission createTap(std::uint32_t counter) const {
        PiccData picc;
        picc.dataTag = kStandardPiccDataTag;
        picc.uid = uid;
        picc.counterBytes = counterBytes(counter);
        picc.randomPadding = padding;

        SdmTapSubmission tap;
        tap.uid = uid;
        tap.piccCiphertext = sealPiccData(picc, keys.metaReadKey);
        tap.macInput = signedInput;
        tap.providedTag = computeSdmTag(keys.fileReadKey, uid, picc.counterBytes,
                                        tap.macInput);
        return tap;
    }
};

struct ManualClock {
    TimePoint now = TimePoint{} + std::chrono::seconds(1'000'000);
    Clock clock() {
        return [this] { return now; };
    }
    void advance(std::chrono::seconds delta) {
        now += delta;
    }
};

void printResult(const std::string& label, const VerificationResult& result) {
    std::cout << label << ": status=" << authStatusName(result.status)
              << " accepted=" << (result.accepted ? "yes" : "no")
              << " counter=" << result.counter
              << " failures=" << result.state.consecutiveFailures << '\n';
    if (!result.message.empty()) {
        std::cout << "  " << result.message << '\n';
    }
}

} // namespace

int main() {
    ManualClock clock;
    VirtualTag tag;

    auto provider = std::make_shared<InMemoryTagKeyProvider>();
    provider->registerKeys(tag.uid, tag.keys);

    AuthPolicy policy;
    policy.maxConsecutiveFailures = 3;
    policy.freezeDuration = std::chrono::seconds(60);
    Ntag424AuthService service(provider, policy, clock.clock());

    std::cout << "NTAG 424 DNA gateway state-machine demo\n";
    printResult("tap counter=1", service.verify(tag.createTap(1)));
    printResult("replay counter=1", service.verify(tag.createTap(1)));
    printResult("rollback counter=0", service.verify(tag.createTap(0)));
    printResult("fresh counter=2", service.verify(tag.createTap(2)));

    SdmTapSubmission forged = tag.createTap(3);
    forged.providedTag[0] ^= 0x01U;
    printResult("bad MAC #1", service.verify(forged));
    printResult("bad MAC #2", service.verify(forged));
    printResult("bad MAC #3 freezes tag", service.verify(forged));
    printResult("valid tap while frozen", service.verify(tag.createTap(4)));

    clock.advance(std::chrono::seconds(61));
    printResult("valid tap after cooldown", service.verify(tag.createTap(4)));

    AuthPolicy exhaustedPolicy;
    exhaustedPolicy.counterLimit = 3;
    Ntag424AuthService exhaustedService(provider, exhaustedPolicy, clock.clock());
    for (std::uint32_t counter = 1; counter <= 3; ++counter) {
        printResult("limited tag counter=" + std::to_string(counter),
                    exhaustedService.verify(tag.createTap(counter)));
    }
    printResult("counter beyond limit=3", exhaustedService.verify(tag.createTap(4)));

    return 0;
}
