// Umbrella header for the knx_firewall C++17 verification library.
//
// Typical use:
//
//   #include "knx_firewall/knx_firewall.hpp"
//
//   knxfw::SecurityPolicy policy;
//   policy.addGroupKey({fireGroup, fireKey, knxfw::SecurityLevel::Encrypted});
//   policy.addAclRule({/*serial*/ std::nullopt, /*sa*/ 0x1101,
//                      /*group*/ 0x0800, /*mask*/ 0xF800,
//                      /*write*/ true, knxfw::SecurityLevel::Encrypted,
//                      "lighting area"});
//
//   auto ccm = [&sessionKey](const knxfw::CcmVerificationRequest& req,
//                            knxfw::ByteVector& plain) {
//       return my_aes128_ccm_verify_decrypt(sessionKey, req, plain);
//   };
//
//   knxfw::KnxFirewall firewall(ccm, std::move(policy));
//   knxfw::InspectionReport report = firewall.inspect(capturedFrame);
//   if (!report.ok()) { reject(report.error); }

#pragma once

#include "knx_firewall/cemi.hpp"
#include "knx_firewall/common.hpp"
#include "knx_firewall/firewall.hpp"
#include "knx_firewall/policy.hpp"
#include "knx_firewall/secure_wrapper.hpp"
