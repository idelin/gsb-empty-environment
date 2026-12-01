#pragma once

#include <string>

namespace sepgate_test {

// 1) Compliant least-privilege matrix: a confined web worker, one bounded
//    transition (no write to the entrypoint), satisfied neverallows and MCS
//    constrained labels. The gate must pass with zero Error findings.
inline const std::string kCompliantPolicy = R"(attribute domain;
attribute net_domain;
attribute mcs_constrained_type;

type httpd_t;
type httpd_exec_t;
type httpd_script_exec_t;
type httpd_content_t;
type httpd_worker_t;
type init_t;
type kernel_t;
type unconfined_t;
type init_exec_t;

typeattribute httpd_t domain, net_domain;
typeattribute httpd_worker_t domain;
typeattribute init_t domain;
typeattribute kernel_t domain;
typeattribute unconfined_t domain;
typeattribute httpd_t mcs_constrained_type;

role role_r;
roletype role_r httpd_t httpd_worker_t;
user user_u;
userrole user_u role_r;

mcs_category c1;
mcs_label httpd_t c1;

allow httpd_t httpd_exec_t:file { read open execute getattr };
allow httpd_t httpd_content_t:file { read open getattr };
allow httpd_worker_t httpd_content_t:file { read open getattr };
allow httpd_worker_t httpd_exec_t:file { read open execute getattr };

type_transition httpd_t httpd_exec_t:process httpd_worker_t;
allow httpd_t httpd_worker_t:process transition;
allow httpd_worker_t httpd_exec_t:file entrypoint;

neverallow httpd_t init_t:process { ptrace dyntransition setcurrent };
neverallow httpd_t init_exec_t:file { write append relabelto create };
neverallow { domain } { init_t kernel_t unconfined_t }:process ptrace;
)";

// 2) The offending allow is expressed through an attribute whose expansion
//    secretly contains httpd_t, which the neverallow names directly.
inline const std::string kNeverallowAttributePolicy = R"(attribute web_domain;
attribute restricted_target;

type httpd_t;
type unconfined_t;

typeattribute httpd_t web_domain;
typeattribute unconfined_t restricted_target;

neverallow httpd_t unconfined_t:process { ptrace dyntransition setcurrent };
allow web_domain restricted_target:process ptrace;
)";

// 2b) Set-difference neverallow: every domain except unconfined_t is barred
//     from ptracing unconfined_t; a concrete httpd_t rule must still fire.
inline const std::string kNeverallowDifferencePolicy = R"(attribute domain;

type httpd_t;
type init_t;
type unconfined_t;

typeattribute httpd_t domain;
typeattribute init_t domain;
typeattribute unconfined_t domain;

neverallow { domain -unconfined_t } unconfined_t:process ptrace;
allow httpd_t unconfined_t:process ptrace;
)";

// 3) Two-hop escape: httpd writes/executes a CGI script entrypoint and
//    transitions to httpd_cgi_t; the CGI domain then plants an init script
//    and transitions to init_t.
inline const std::string kTwoHopEscapePolicy = R"(attribute domain;

type httpd_t;
type cgi_script_t;
type httpd_cgi_t;
type init_script_t;
type init_t;

typeattribute httpd_t domain;
typeattribute httpd_cgi_t domain;
typeattribute init_t domain;

allow httpd_t cgi_script_t:file { create open read write append execute getattr };
type_transition httpd_t cgi_script_t:process httpd_cgi_t;
allow httpd_t httpd_cgi_t:process transition;
allow httpd_cgi_t cgi_script_t:file entrypoint;

allow httpd_cgi_t init_script_t:file { create open read write append execute getattr };
type_transition httpd_cgi_t init_script_t:process init_t;
allow httpd_cgi_t init_t:process transition;
allow init_t init_script_t:file entrypoint;
)";

// 3b) Negative control: the first hop lacks write/relabel on the entrypoint,
//     so the chain cannot be planted and no escape path is reported.
inline const std::string kTwoHopNoWritePolicy = R"(attribute domain;

type httpd_t;
type cgi_script_t;
type httpd_cgi_t;
type init_script_t;
type init_t;

typeattribute httpd_t domain;
typeattribute httpd_cgi_t domain;
typeattribute init_t domain;

allow httpd_t cgi_script_t:file { read open execute getattr };
type_transition httpd_t cgi_script_t:process httpd_cgi_t;
allow httpd_t httpd_cgi_t:process transition;
allow httpd_cgi_t cgi_script_t:file entrypoint;

allow httpd_cgi_t init_script_t:file { create open read write append execute getattr };
type_transition httpd_cgi_t init_script_t:process init_t;
allow httpd_cgi_t init_t:process transition;
allow init_t init_script_t:file entrypoint;
)";

// 3c) Direct process injection via ptrace into kernel_t.
inline const std::string kInjectionPolicy = R"(attribute domain;

type container_t;
type kernel_t;

typeattribute container_t domain;
typeattribute kernel_t domain;

allow container_t kernel_t:process ptrace;
)";

// 3d) A low domain can load/set the enforcing policy itself.
inline const std::string kPolicyControlPolicy = R"(
type httpd_t;
type security_t;

allow httpd_t security_t:security { load_policy setenforce };
)";

// 3e) Planting the entrypoint via relabelto (instead of write) still composes
//     a write-transition escalation step.
inline const std::string kRelabelToTransitionPolicy = R"(
type httpd_t;
type bin_exec_t;
type httpd_relabel_domain_t;

allow httpd_t bin_exec_t:file { relabelto execute };
type_transition httpd_t bin_exec_t:process httpd_relabel_domain_t;
allow httpd_t httpd_relabel_domain_t:process transition;
allow httpd_relabel_domain_t bin_exec_t:file entrypoint;
)";

// 3f) Dynamic process injection primitives setcurrent/dyntransition.
inline const std::string kDynamicInjectionPolicy = R"(
type container_t;
type unconfined_t;

allow container_t unconfined_t:process { setcurrent dyntransition };
)";

// 4) A restricted network service domain wrongly left permissive.
inline const std::string kPermissiveHttpdPolicy = R"(attribute domain;

type httpd_t;
type unconfined_t;

typeattribute httpd_t domain;
typeattribute unconfined_t domain;

permissive httpd_t;
)";

// 4b) A permissive migration domain explicitly on the whitelist is accepted.
inline const std::string kPermissiveWhitelistOkPolicy = R"(
type migration_audit_t;

permissive migration_audit_t;
)";

// 4c) A permissive domain that is not on the configured whitelist is blocked.
inline const std::string kPermissiveWhitelistBadPolicy = R"(
type rogue_perm_t;

permissive rogue_perm_t;
)";

// 5) Two tenant container types in disjoint MCS categories c1/c2 with mutual
//    access and no mcs_constrained_type anywhere.
inline const std::string kMcsCrossTenantBadPolicy = R"(attribute mcs_constrained_type;

type container_tenant_a_t;
type container_tenant_b_t;

mcs_category c1;
mcs_category c2;
mcs_label container_tenant_a_t c1;
mcs_label container_tenant_b_t c2;

allow container_tenant_a_t container_tenant_b_t:file { read write open getattr };
allow container_tenant_b_t container_tenant_a_t:file { read write open getattr };
)";

// 5b) Same cross-category rules but both tenant types carry the MCS constraint
//     attribute; the kernel MCS boundary enforces isolation.
inline const std::string kMcsCrossTenantGoodPolicy = R"(attribute mcs_constrained_type;

type container_tenant_a_t;
type container_tenant_b_t;

typeattribute container_tenant_a_t mcs_constrained_type;
typeattribute container_tenant_b_t mcs_constrained_type;

mcs_category c1;
mcs_category c2;
mcs_label container_tenant_a_t c1;
mcs_label container_tenant_b_t c2;

allow container_tenant_a_t container_tenant_b_t:file { read write open getattr };
allow container_tenant_b_t container_tenant_a_t:file { read write open getattr };
)";

// 5c) One shared container type instantiated across c1 and c2 without the
//     constraint attribute; self-allow rules become cross-tenant leaks.
inline const std::string kMcsSingleContainerBadPolicy = R"(
type container_t;

mcs_label container_t c1;
mcs_label container_t c2;

allow container_t container_t:file { read write };
)";

// Parser/expansion coverage policy.
inline const std::string kParserCoveragePolicy = R"(attribute domain;
attribute web_attr { httpd_t www_t };

type httpd_t;
type www_t;
type init_t;
type www_worker_t;

typeattribute httpd_t domain;
typeattribute www_t web_attr;

role r_web;
roletype r_web httpd_t www_t;
user u_alice;
userrole u_alice r_web;

permissive { www_t };

mcs_category c1;
mcs_label httpd_t { c1 c2 };

allow { httpd_t www_t } init_t:process transition;
dontaudit httpd_t init_t:process signal;
auditallow httpd_t www_t:file read;
neverallow { domain -init_t } init_t:process ptrace;
type_transition httpd_t www_t:process www_worker_t;
)";

} // namespace sepgate_test
