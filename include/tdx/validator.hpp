#pragma once

#include "tdx/pamt.hpp"
#include "tdx/sept.hpp"
#include "tdx/types.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace tdx {

struct VcpuState {
    TdId td{0};
    Epoch epoch{0};
    bool active{true};
};

class TdxValidator {
public:
    explicit TdxValidator(TdxConfig config = TdxConfig::four_level());

    [[nodiscard]] const TdxConfig& config() const noexcept { return config_; }
    [[nodiscard]] const Pamt& pamt() const noexcept { return pamt_; }
    [[nodiscard]] const SecureEpt& sept() const noexcept { return sept_; }
    [[nodiscard]] const SeptTableSet& sept_tables() const noexcept {
        return tables_;
    }

    void set_stop_on_first_error(bool value) noexcept {
        config_.stop_on_first_error = value;
    }

    void set_td_epoch(TdId td, Epoch epoch);
    [[nodiscard]] Epoch td_epoch(TdId td) const noexcept;
    [[nodiscard]] std::uint64_t td_track_count(TdId td) const noexcept;

    void register_vcpu(VcpuId id, TdId td, Epoch epoch, bool active = true);
    bool update_vcpu_epoch(VcpuId id, Epoch epoch);
    bool deactivate_vcpu(VcpuId id);
    [[nodiscard]] const VcpuState* vcpu(VcpuId id) const noexcept;

    bool set_pamt_page(const PamtPage& page, std::string* error = nullptr);
    bool seed_sept_entry(const SeptEntry& entry, std::string* error = nullptr);
    bool register_sept_table(const SeptTablePage& table,
                             std::string* error = nullptr);
    bool set_sept_table_slot(TdId td, Frame frame, std::size_t slot,
                             bool occupied, std::string* error = nullptr);

    [[nodiscard]] StepResult apply(const Seamcall& call);
    [[nodiscard]] StepResult apply(const Seamcall& call,
                                   std::size_t step_index);
    [[nodiscard]] ValidationReport apply_sequence(
        const std::vector<Seamcall>& calls);
    [[nodiscard]] ValidationReport validate(
        const std::vector<Seamcall>& calls) const;

private:
    [[nodiscard]] StepResult apply_impl(const Seamcall& call,
                                        std::size_t step_index);

    [[nodiscard]] StepResult validate_page_add(const Seamcall& call,
                                               std::size_t step_index);
    [[nodiscard]] StepResult validate_promote(const Seamcall& call,
                                              std::size_t step_index);
    [[nodiscard]] StepResult validate_demote(const Seamcall& call,
                                             std::size_t step_index);
    [[nodiscard]] StepResult validate_block(const Seamcall& call,
                                            std::size_t step_index);
    [[nodiscard]] StepResult validate_unblock(const Seamcall& call,
                                              std::size_t step_index);
    [[nodiscard]] StepResult validate_track(const Seamcall& call,
                                            std::size_t step_index);
    [[nodiscard]] StepResult validate_remove(const Seamcall& call,
                                             std::size_t step_index);
    [[nodiscard]] StepResult validate_reclaim(const Seamcall& call,
                                              std::size_t step_index);

    Violation* fail(StepResult& result, const Seamcall& call,
                    ViolationCode code, Frame frame, Gpa gpa,
                    std::string detail);
    bool check_private_range(const Seamcall& call, Gpa base,
                             std::uint64_t size, StepResult& result);
    [[nodiscard]] bool check_call_epoch(const Seamcall& call,
                                        StepResult& result);
    [[nodiscard]] TlbEpochEvidence tlb_evidence(
        const Seamcall& call, const SeptEntry* entry) const;
    [[nodiscard]] bool stale_vcpus(TdId td, Epoch current,
                                   std::vector<VcpuEpoch>* stale) const;

    void ensure_td(TdId td, Epoch epoch);
    [[nodiscard]] Epoch current_epoch(TdId td) const noexcept;

    TdxConfig config_;
    Pamt pamt_;
    SecureEpt sept_;
    SeptTableSet tables_;
    std::map<TdId, Epoch> td_epochs_;
    std::map<TdId, std::uint64_t> td_track_counts_;
    std::map<VcpuId, VcpuState> vcpus_;
};

}  // namespace tdx
