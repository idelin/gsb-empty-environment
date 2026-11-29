#ifndef SELINUX_GUARD_TEST_POLICY_FIXTURE_HPP
#define SELINUX_GUARD_TEST_POLICY_FIXTURE_HPP

#include "selinux_guard/policy.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace selinux_guard_test {

class ByteWriter {
public:
    void u8(std::uint8_t value)
    {
        bytes_.push_back(value);
    }

    void u16(std::uint16_t value)
    {
        bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    }

    void u32(std::uint32_t value)
    {
        bytes_.push_back(static_cast<std::uint8_t>(value & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
        bytes_.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
    }

    void u64(std::uint64_t value)
    {
        u32(static_cast<std::uint32_t>(value & 0xFFFFFFFFU));
        u32(static_cast<std::uint32_t>((value >> 32U) & 0xFFFFFFFFU));
    }

    void raw(const std::uint8_t *data, std::size_t size)
    {
        bytes_.insert(bytes_.end(), data, data + size);
    }

    void text(std::string_view text)
    {
        for (char character : text) {
            bytes_.push_back(static_cast<std::uint8_t>(character));
        }
    }

    void string(const std::string &text, bool allow_empty = false)
    {
        if (text.empty() && allow_empty) {
            u32(0U);
            return;
        }
        u32(static_cast<std::uint32_t>(text.size() + 1U));
        this->text(text);
        u8(0U);
    }

    void table_header(std::uint32_t nprim, std::uint32_t count)
    {
        u32(nprim);
        u32(count);
    }

    void ebitmap(const std::vector<std::uint32_t> &ids)
    {
        struct Node {
            std::uint32_t startbit = 0U;
            std::uint64_t map = 0U;
        };
        constexpr std::uint32_t mapsize = 64U;
        std::vector<Node> nodes;
        std::uint32_t highbit = 0U;
        for (std::uint32_t id : ids) {
            if (id == 0U) {
                continue;
            }
            const std::uint32_t bit = id - 1U;
            const std::uint32_t startbit = (bit / mapsize) * mapsize;
            const std::uint32_t shift = bit % mapsize;
            const auto it = std::find_if(nodes.begin(), nodes.end(),
                                         [startbit](const Node &node) {
                                             return node.startbit == startbit;
                                         });
            if (it == nodes.end()) {
                Node node;
                node.startbit = startbit;
                node.map = std::uint64_t{1U} << shift;
                nodes.push_back(node);
            } else {
                it->map |= std::uint64_t{1U} << shift;
            }
            highbit = std::max(highbit, bit + 1U);
        }
        std::sort(nodes.begin(), nodes.end(), [](const Node &left, const Node &right) {
            return left.startbit < right.startbit;
        });
        u32(mapsize);
        u32(highbit);
        u32(static_cast<std::uint32_t>(nodes.size()));
        for (const Node &node : nodes) {
            u32(node.startbit);
            u64(node.map);
        }
    }

    const std::vector<std::uint8_t> &bytes() const noexcept
    {
        return bytes_;
    }

    std::vector<std::uint8_t> take()
    {
        return std::move(bytes_);
    }

private:
    std::vector<std::uint8_t> bytes_;
};

inline void permission_table(ByteWriter &writer,
                             const std::vector<std::pair<std::string, std::uint32_t>> &permissions)
{
    writer.table_header(static_cast<std::uint32_t>(permissions.size()),
                        static_cast<std::uint32_t>(permissions.size()));
    for (const auto &permission : permissions) {
        writer.string(permission.first);
        writer.u32(permission.second);
    }
}

inline void object_class(ByteWriter &writer, const std::string &name, std::uint32_t value,
                         const std::string &common,
                         const std::vector<std::pair<std::string, std::uint32_t>> &permissions)
{
    writer.string(name);
    writer.u32(value);
    permission_table(writer, permissions);
    writer.string(common, true);
}

inline void common_class(ByteWriter &writer, const std::string &name, std::uint32_t value,
                         const std::vector<std::pair<std::string, std::uint32_t>> &permissions)
{
    writer.string(name);
    writer.u32(value);
    permission_table(writer, permissions);
}

inline void type_symbol(ByteWriter &writer, const std::string &name, std::uint32_t value)
{
    writer.string(name);
    writer.u32(value);
    writer.u32(value);
    writer.u32(selinux_guard::kTypeFlavorType);
}

inline void type_attribute(ByteWriter &writer, const std::string &name, std::uint32_t value,
                           const std::vector<std::uint32_t> &members)
{
    writer.string(name);
    writer.u32(value);
    writer.u32(0U);
    writer.u32(selinux_guard::kTypeFlavorAttribute);
    writer.ebitmap(members);
}

inline void normal_rule(ByteWriter &writer, std::uint16_t source, std::uint16_t target,
                        std::uint16_t target_class, std::uint16_t specified,
                        std::uint32_t permissions)
{
    writer.u16(source);
    writer.u16(target);
    writer.u16(target_class);
    writer.u16(specified);
    writer.u32(permissions);
}

inline void type_transition(ByteWriter &writer, std::uint16_t source, std::uint16_t target,
                            std::uint16_t target_class, std::uint16_t specified,
                            std::uint32_t result_type)
{
    writer.u16(source);
    writer.u16(target);
    writer.u16(target_class);
    writer.u16(specified);
    writer.u32(result_type);
}

inline void xperm_rule(ByteWriter &writer, std::uint16_t source, std::uint16_t target,
                       std::uint16_t target_class, std::uint8_t xperm_specified,
                       std::uint8_t driver, const std::array<std::uint32_t, 8U> &words)
{
    writer.u16(source);
    writer.u16(target);
    writer.u16(target_class);
    writer.u16(selinux_guard::kAvtabXpermsAllowed);
    writer.u8(xperm_specified);
    writer.u8(driver);
    for (std::uint32_t word : words) {
        writer.u32(word);
    }
}

inline void boolean_expression(ByteWriter &writer, std::uint32_t boolean_id)
{
    writer.u32(1U);
    writer.u32(static_cast<std::uint32_t>(selinux_guard::CondOp::boolean));
    writer.u32(boolean_id);
}

inline std::vector<std::uint8_t> make_policy(std::uint32_t version = 33U)
{
    ByteWriter writer;
    writer.u32(selinux_guard::kPolicyMagic);
    writer.text("SE Linux");
    writer.u32(version);
    writer.u32(0U);

    writer.table_header(5U, 4U);
    object_class(writer, "process", 1U, "",
                 {{"transition", 1U}, {"ptrace", 2U}, {"execute", 3U}, {"fork", 4U}});
    object_class(writer, "file", 2U, "file_common",
                 {{"read", 3U}, {"write", 4U}, {"execute", 5U}, {"entrypoint", 6U}});
    object_class(writer, "security", 3U, "",
                 {{"setenforce", 1U}, {"load_policy", 2U}});
    object_class(writer, "chr_file", 4U, "file_common", {});

    writer.table_header(2U, 1U);
    common_class(writer, "file_common", 1U, {{"getattr", 1U}, {"ioctl", 2U}});

    writer.table_header(11U, 10U);
    type_symbol(writer, "untrusted_app", 1U);
    type_symbol(writer, "httpd_t", 2U);
    type_symbol(writer, "init_t", 3U);
    type_symbol(writer, "kernel_t", 4U);
    type_symbol(writer, "helper_t", 5U);
    type_symbol(writer, "helper_exec_t", 6U);
    type_symbol(writer, "init_exec_t", 7U);
    type_symbol(writer, "untrusted_exec_t", 8U);
    type_symbol(writer, "device_t", 9U);
    type_symbol(writer, "helper_tmp_t", 10U);

    writer.table_header(15U, 3U);
    type_attribute(writer, "app_domain", 12U, {1U, 2U});
    type_attribute(writer, "priv_domain", 13U, {3U, 4U});
    type_attribute(writer, "file_type", 14U, {6U, 7U, 8U});

    writer.table_header(3U, 2U);
    writer.string("object_r");
    writer.u32(1U);
    writer.ebitmap({});
    writer.ebitmap({1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U});
    writer.string("system_r");
    writer.u32(2U);
    writer.ebitmap({});
    writer.ebitmap({1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U});

    writer.table_header(2U, 1U);
    writer.string("system_u");
    writer.u32(1U);
    writer.ebitmap({1U, 2U});

    writer.table_header(2U, 1U);
    writer.string("hidden_grant");
    writer.u32(1U);
    writer.u32(0U);

    writer.table_header(0U, 0U);
    writer.table_header(0U, 0U);

    writer.u32(12U);
    normal_rule(writer, 12U, 13U, 3U, selinux_guard::kAvtabAllowed, 1U);
    normal_rule(writer, 1U, 3U, 1U, selinux_guard::kAvtabAllowed, 2U);
    normal_rule(writer, 1U, 5U, 1U, selinux_guard::kAvtabAllowed, 1U);
    normal_rule(writer, 1U, 6U, 2U, selinux_guard::kAvtabAllowed,
                (1U << 4U) | (1U << 5U));
    normal_rule(writer, 5U, 3U, 1U, selinux_guard::kAvtabAllowed, 1U);
    normal_rule(writer, 5U, 7U, 2U, selinux_guard::kAvtabAllowed,
                (1U << 4U) | (1U << 5U));
    normal_rule(writer, 1U, 7U, 2U, selinux_guard::kAvtabAllowed, 1U << 3U);
    normal_rule(writer, 1U, 9U, 4U, selinux_guard::kAvtabAllowed, 1U << 1U);
    normal_rule(writer, 1U, 4U, 1U, selinux_guard::kAvtabAuditDeny, 0xFFFFFFFFU);

    std::array<std::uint32_t, 8U> xbits{};
    xbits[0] = (1U << 0U) | (1U << 5U);
    xbits[7] = 1U << 31U;
    xperm_rule(writer, 1U, 9U, 4U, 1U, 1U, xbits);

    type_transition(writer, 1U, 6U, 1U,
                    static_cast<std::uint16_t>(selinux_guard::kAvtabTransition |
                                               selinux_guard::kAvtabType),
                    5U);
    type_transition(writer, 5U, 7U, 1U,
                    static_cast<std::uint16_t>(selinux_guard::kAvtabTransition |
                                               selinux_guard::kAvtabType),
                    3U);

    writer.u32(1U);
    writer.u32(0U);
    boolean_expression(writer, 1U);
    writer.u32(1U);
    normal_rule(writer, 2U, 4U, 3U, selinux_guard::kAvtabAllowed, 2U);
    writer.u32(1U);
    normal_rule(writer, 1U, 4U, 3U, selinux_guard::kAvtabAllowed, 2U);

    writer.u32(1U);
    writer.u32(1U);
    writer.u32(6U);
    writer.u32(1U);
    writer.u32(5U);
    writer.string("helper");

    return writer.take();
}

inline void patch_u32(std::vector<std::uint8_t> &payload, std::size_t offset,
                      std::uint32_t value)
{
    payload[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    payload[offset + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    payload[offset + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    payload[offset + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

} // namespace selinux_guard_test

#endif // SELINUX_GUARD_TEST_POLICY_FIXTURE_HPP
