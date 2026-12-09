// C ABI wrapper around the header-only C++20 core.
#include "oglp/oglp_c.h"
#include "oglp/oglp.hpp"

#include <cstdlib>
#include <cstring>

struct oglp_workspace {
    oglp::Workspace ws;
};

namespace {

oglp::Options to_cpp_options(const oglp_options* opt) {
    oglp::Options o;
    if (opt == nullptr) return o;
    if (opt->max_sweeps > 0) o.max_sweeps = opt->max_sweeps;
    if (opt->gap_tol > 0.0 && opt->gap_tol < 1.0) o.gap_tol = opt->gap_tol;
    if (opt->group_tol > 0.0 && opt->group_tol < 1.0) o.group_tol = opt->group_tol;
    if (opt->metric_interval > 0) o.metric_interval = opt->metric_interval;
    o.shuffled = opt->shuffled != 0;
    o.seed = static_cast<uint64_t>(opt->seed);
    if (opt->clamp_margin > 0.0 && opt->clamp_margin < 0.5)
        o.clamp_margin = opt->clamp_margin;
    return o;
}

void to_c_report(const oglp::CertReport& r, int sweeps, oglp_report* out) {
    if (out == nullptr) return;
    out->rel_gap = r.rel_gap;
    out->acc_rel = r.acc_rel;
    out->norm_violation = r.norm_violation;
    out->max_group_res = r.max_group_res;
    out->abs_gap = r.abs_gap;
    out->primal_obj = r.primal_obj;
    out->dual_obj = r.dual_obj;
    out->finite = r.finite ? 1 : 0;
    out->sweeps = sweeps;
}

} // namespace

extern "C" const char* oglp_status_message(int status) {
    return oglp::status_message(static_cast<oglp::Status>(status));
}

extern "C" void oglp_options_default(oglp_options* opt) {
    if (opt == nullptr) return;
    std::memset(opt, 0, sizeof(*opt));
    oglp::Options d;
    opt->max_sweeps = d.max_sweeps;
    opt->gap_tol = d.gap_tol;
    opt->group_tol = d.group_tol;
    opt->metric_interval = d.metric_interval;
    opt->shuffled = 0;
    opt->seed = 0;
    opt->clamp_margin = d.clamp_margin;
}

extern "C" void oglp_report_zero(oglp_report* rep) {
    if (rep != nullptr) std::memset(rep, 0, sizeof(*rep));
}

extern "C" oglp_workspace* oglp_create(int n, int group_count,
                                      const int* group_offset,
                                      const int* group_indices, int* status) {
    oglp_workspace* h = static_cast<oglp_workspace*>(std::calloc(1, sizeof(oglp_workspace)));
    if (h == nullptr) {
        if (status != nullptr) *status = OGLP_INTERNAL_ERROR;
        return nullptr;
    }
    oglp::Status st = h->ws.configure(n, group_count, group_offset, group_indices);
    if (st != oglp::Status::Ok) {
        std::free(h);
        if (status != nullptr) *status = static_cast<int>(st);
        return nullptr;
    }
    if (status != nullptr) *status = OGLP_OK;
    return h;
}

extern "C" void oglp_destroy(oglp_workspace* ws) {
    if (ws != nullptr) std::free(ws);
}

extern "C" int oglp_n(const oglp_workspace* ws) {
    return ws != nullptr ? ws->ws.n() : 0;
}

extern "C" int oglp_groups(const oglp_workspace* ws) {
    return ws != nullptr ? ws->ws.groups() : 0;
}

extern "C" int oglp_memberships(const oglp_workspace* ws) {
    return ws != nullptr ? ws->ws.memberships() : 0;
}

extern "C" int oglp_solve(oglp_workspace* ws, const double* y,
                          const double* weights, double* x_out,
                          double* lambda_out, const oglp_options* opt,
                          oglp_report* rep) {
    if (ws == nullptr) return OGLP_NOT_CONFIGURED;
    oglp::Options cpp_opt = to_cpp_options(opt);
    oglp::CertReport cr;
    int sweeps = 0;
    oglp::Status st = ws->ws.solve(y, weights, x_out, lambda_out, cpp_opt, &cr, &sweeps);
    to_c_report(cr, sweeps, rep);
    return static_cast<int>(st);
}

extern "C" int oglp_solve_once(int n, int group_count,
                               const int* group_offset,
                               const int* group_indices, const double* y,
                               const double* weights, double* x_out,
                               double* lambda_out, const oglp_options* opt,
                               oglp_report* rep) {
    oglp::Options cpp_opt = to_cpp_options(opt);
    oglp::CertReport cr;
    int sweeps = 0;
    oglp::Status st = oglp::solve_once(n, group_count, group_offset, group_indices,
                                       y, weights, x_out, lambda_out,
                                       cpp_opt, &cr, &sweeps);
    to_c_report(cr, sweeps, rep);
    return static_cast<int>(st);
}

extern "C" int oglp_verify(int n, int group_count, const int* group_offset,
                           const int* group_indices, const double* weights,
                           const double* y, const double* x,
                           const double* lambda, oglp_report* rep) {
    oglp::CertReport cr = oglp::detail::evaluate_certificate(
        n, group_count, group_offset, group_indices, weights, y, x, lambda, nullptr);
    to_c_report(cr, 0, rep);
    return cr.finite ? OGLP_OK : OGLP_INTERNAL_ERROR;
}
