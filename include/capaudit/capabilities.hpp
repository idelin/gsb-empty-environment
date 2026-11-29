#ifndef CAPAUDIT_CAPABILITIES_HPP
#define CAPAUDIT_CAPABILITIES_HPP

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace capaudit {

// Linux capabilities(7) numeric indices, CAP_CHOWN(0) .. CAP_CHECKPOINT_RESTORE(40).
constexpr int CAP_CHOWN = 0;
constexpr int CAP_DAC_OVERRIDE = 1;
constexpr int CAP_DAC_READ_SEARCH = 2;
constexpr int CAP_FOWNER = 3;
constexpr int CAP_FSETID = 4;
constexpr int CAP_KILL = 5;
constexpr int CAP_SETGID = 6;
constexpr int CAP_SETUID = 7;
constexpr int CAP_SETPCAP = 8;
constexpr int CAP_LINUX_IMMUTABLE = 9;
constexpr int CAP_NET_BIND_SERVICE = 10;
constexpr int CAP_NET_BROADCAST = 11;
constexpr int CAP_NET_ADMIN = 12;
constexpr int CAP_NET_RAW = 13;
constexpr int CAP_IPC_LOCK = 14;
constexpr int CAP_IPC_OWNER = 15;
constexpr int CAP_SYS_MODULE = 16;
constexpr int CAP_SYS_RAWIO = 17;
constexpr int CAP_SYS_CHROOT = 18;
constexpr int CAP_SYS_PTRACE = 19;
constexpr int CAP_SYS_PACCT = 20;
constexpr int CAP_SYS_ADMIN = 21;
constexpr int CAP_SYS_BOOT = 22;
constexpr int CAP_SYS_NICE = 23;
constexpr int CAP_SYS_RESOURCE = 24;
constexpr int CAP_SYS_TIME = 25;
constexpr int CAP_SYS_TTY_CONFIG = 26;
constexpr int CAP_MKNOD = 27;
constexpr int CAP_LEASE = 28;
constexpr int CAP_AUDIT_WRITE = 29;
constexpr int CAP_AUDIT_CONTROL = 30;
constexpr int CAP_SETFCAP = 31;
constexpr int CAP_MAC_OVERRIDE = 32;
constexpr int CAP_MAC_ADMIN = 33;
constexpr int CAP_SYSLOG = 34;
constexpr int CAP_WAKE_ALARM = 35;
constexpr int CAP_BLOCK_SUSPEND = 36;
constexpr int CAP_AUDIT_READ = 37;
constexpr int CAP_PERFMON = 38;
constexpr int CAP_BPF = 39;
constexpr int CAP_CHECKPOINT_RESTORE = 40;

constexpr int CAP_LAST_CAP = 40;
constexpr unsigned CAP_COUNT = 41u;

// A 64-bit Linux capability set. Bit n corresponds to capability n.
class CapSet {
public:
    using mask_t = std::uint64_t;

    constexpr CapSet() = default;
    constexpr explicit CapSet(mask_t mask) : mask_(mask) {}
    CapSet(std::initializer_list<int> caps) {
        for (int cap : caps) {
            add(cap);
        }
    }

    constexpr mask_t mask() const noexcept { return mask_; }

    constexpr bool empty() const noexcept { return mask_ == 0u; }

    constexpr bool contains(int cap) const noexcept {
        return cap >= 0 && cap <= CAP_LAST_CAP &&
               (mask_ & (mask_t{1} << static_cast<unsigned>(cap))) != 0u;
    }

    CapSet& add(int cap) {
        mask_ |= bit(cap);
        return *this;
    }

    CapSet& remove(int cap) {
        mask_ &= ~bit(cap);
        return *this;
    }

    CapSet& clear() noexcept {
        mask_ = 0u;
        return *this;
    }

    constexpr bool isSubsetOf(const CapSet& other) const noexcept {
        return (mask_ & ~other.mask_) == 0u;
    }

    unsigned count() const noexcept {
        mask_t value = mask_;
        unsigned n = 0u;
        while (value != 0u) {
            value &= value - 1u;
            ++n;
        }
        return n;
    }

    std::vector<int> list() const {
        std::vector<int> out;
        for (int cap = 0; cap <= CAP_LAST_CAP; ++cap) {
            if (contains(cap)) {
                out.push_back(cap);
            }
        }
        return out;
    }

    constexpr CapSet operator|(const CapSet& rhs) const noexcept {
        return CapSet(mask_ | rhs.mask_);
    }
    constexpr CapSet operator&(const CapSet& rhs) const noexcept {
        return CapSet(mask_ & rhs.mask_);
    }
    constexpr CapSet operator^(const CapSet& rhs) const noexcept {
        return CapSet(mask_ ^ rhs.mask_);
    }
    constexpr CapSet operator~() const noexcept {
        return CapSet(~mask_);
    }
    CapSet& operator|=(const CapSet& rhs) noexcept {
        mask_ |= rhs.mask_;
        return *this;
    }
    CapSet& operator&=(const CapSet& rhs) noexcept {
        mask_ &= rhs.mask_;
        return *this;
    }
    CapSet& operator^=(const CapSet& rhs) noexcept {
        mask_ ^= rhs.mask_;
        return *this;
    }

    constexpr bool operator==(const CapSet& rhs) const noexcept {
        return mask_ == rhs.mask_;
    }
    constexpr bool operator!=(const CapSet& rhs) const noexcept {
        return mask_ != rhs.mask_;
    }

private:
    static constexpr mask_t bit(int cap) {
        return mask_t{1} << static_cast<unsigned>(cap);
    }

    mask_t mask_ = 0u;
};

constexpr CapSet::mask_t ALL_CAPS_MASK =
    (CapSet::mask_t{1} << CAP_COUNT) - CapSet::mask_t{1};
constexpr CapSet ALL_CAPS(ALL_CAPS_MASK);
constexpr CapSet NO_CAPS{};

// Default high-risk capabilities used by the reachability engine.
CapSet defaultHighRiskCaps();

// Human readable name, e.g. "cap_sys_admin"; returns "cap_<n>" for unknown bits.
const char* capName(int cap);

}  // namespace capaudit

#endif  // CAPAUDIT_CAPABILITIES_HPP
