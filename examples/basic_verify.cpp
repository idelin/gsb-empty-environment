// Minimal embedding example for the sshv handshake verification library.
// Build against libsshv.a with the same C++17 strict warning flags.

#include "sshv/sshv.hpp"

#include <cstdio>

int main() {
    using namespace sshv;

    // 1) Strict version-line gate: SSH-2.0 only, <= 255 bytes.
    VersionInfo version;
    const Error versionError =
        parseVersionLine("SSH-2.0-ExampleGateway_1.0", version);
    std::printf("version parse: %s (software=%s, ssh2=%d)\n",
                errorToString(versionError), version.software.c_str(),
                static_cast<int>(version.isSsh2));

    // 2) Weak-algorithm policy lookup.
    AlgorithmPolicy policy;
    std::printf("policy: ssh-dss weak=%d, aes128-ctr weak=%d, "
                "arcfour256 weak=%d\n",
                static_cast<int>(policy.isWeak("ssh-dss")),
                static_cast<int>(policy.isWeak("aes128-ctr")),
                static_cast<int>(policy.isWeak("arcfour256")));

    // 3) Streaming inspector consuming a raw version line from one direction.
    HandshakeInspector inspector;
    const Error feedError =
        inspector.feedText(Direction::Client, "SSH-2.0-ExampleGateway_1.0\r\n");
    std::printf("inspector feed: %s; joint strict active=%d\n",
                errorToString(feedError), static_cast<int>(inspector.strictActive()));

    // A SSH-1.99 peer is rejected at the version gate.
    HandshakeInspector downgrade;
    const Error downgradeError =
        downgrade.feedText(Direction::Server, "SSH-1.99-Legacy_7.4\r\n");
    std::printf("SSH-1.99 feed: %s\n", errorToString(downgradeError));

    const bool ok = versionError == Error::Ok && feedError == Error::Ok &&
                    downgradeError == Error::VersionDowngrade &&
                    policy.isWeak("ssh-dss") && !policy.isWeak("aes128-ctr");
    std::printf("example %s\n", ok ? "OK" : "FAILED");
    return ok ? 0 : 1;
}
