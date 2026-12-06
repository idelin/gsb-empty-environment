// cmc_tool: command-line front-end for the cmc_verify library.
//
// Subcommands:
//   dump <der-file> [--kind request|response|auto]
//       Parse and print the CMC control set.
//   verify-request --der <request.der> --key <shared-secret>
//       Strictly parse and verify a Full PKI Request (proofs + replay table
//       local to the process). Exit 0 on success, 1 on verification failure,
//       2 on usage / IO / parse errors.
//   verify-response --request <request.der> --response <response.der>
//                   --key <shared-secret>
//       Verify the request proofs and the response nonce/transaction echo.
//   unwrap <cms.der> <out-cmc.der>
//       Extract the PKIData/PKIResponse DER from a CMS ContentInfo/SignedData.

#include "cmc_verify/cmc.hpp"
#include "cmc_verify/replay.hpp"
#include "cmc_verify/verifier.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace cmc_verify;

namespace {

Bytes readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  Bytes data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return data;
}

bool writeFile(const std::string& path, const Bytes& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
  return static_cast<bool>(out);
}

struct Options {
  std::string der;
  std::string request;
  std::string response;
  std::string key;
  std::string kind = "auto";
  std::string out;
};

std::string usage() {
  return "Usage:\n"
         "  cmc_tool dump <der-file> [--kind request|response|auto]\n"
         "  cmc_tool verify-request --der <request.der> --key <secret>\n"
         "  cmc_tool verify-response --request <request.der> "
         "--response <response.der> --key <secret>\n"
         "  cmc_tool unwrap <cms.der> <out-cmc.der>\n";
}

// Minimal flag parser: returns false and prints usage on unknown/missing args.
bool parseFlags(int argc, char** argv, Options& opt, std::vector<std::string>& positional) {
  for (int i = 0; i < argc; ++i) {
    std::string arg = argv[i];
    auto next = [&](const std::string& name) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "missing value for " << name << "\n";
        return {};
      }
      return argv[++i];
    };
    if (arg == "--der") opt.der = next(arg);
    else if (arg == "--request") opt.request = next(arg);
    else if (arg == "--response") opt.response = next(arg);
    else if (arg == "--key") opt.key = next(arg);
    else if (arg == "--kind") opt.kind = next(arg);
    else if (arg == "--out") opt.out = next(arg);
    else if (arg.rfind("--", 0) == 0) {
      std::cerr << "unknown option " << arg << "\n";
      return false;
    } else {
      positional.push_back(arg);
    }
  }
  return true;
}

int cmdDump(const Options& opt, const std::vector<std::string>& positional) {
  const std::string path = positional.empty() ? opt.der : positional[0];
  if (path.empty()) {
    std::cerr << usage();
    return 2;
  }
  Bytes data = readFile(path);
  if (data.empty()) {
    std::cerr << "ERROR: cannot read or empty file: " << path << "\n";
    return 2;
  }
  Result<CmcMessage> parsed;
  if (opt.kind == "request") parsed = parsePkiData(ByteSpan(data.data(), data.size()));
  else if (opt.kind == "response")
    parsed = parsePkiResponse(ByteSpan(data.data(), data.size()));
  else {
    parsed = parsePkiData(ByteSpan(data.data(), data.size()));
    if (!parsed.ok()) parsed = parsePkiResponse(ByteSpan(data.data(), data.size()));
  }
  if (!parsed.ok()) {
    std::cerr << "PARSE FAIL: " << parsed.error.message() << "\n";
    return 2;
  }
  std::cout << describeMessage(*parsed) << "\n";
  return 0;
}

int cmdVerifyRequest(const Options& opt) {
  if (opt.der.empty() || opt.key.empty()) {
    std::cerr << usage();
    return 2;
  }
  Bytes data = readFile(opt.der);
  if (data.empty()) {
    std::cerr << "ERROR: cannot read or empty file: " << opt.der << "\n";
    return 2;
  }
  RequestPolicy policy;
  policy.sharedSecret = opt.key;
  ReplayTable replay;
  policy.replayTable = &replay;
  VerifyReport report = verifyRequestBytes(ByteSpan(data.data(), data.size()), policy);
  if (report.ok) {
    std::cout << "OK: CMC Full PKI Request verified "
                 "(controls, identityProofV2, popLinkWitnessV2, replay table)\n";
    return 0;
  }
  std::cerr << "FAIL: " << report.message() << "\n";
  return 1;
}

int cmdVerifyResponse(const Options& opt) {
  if (opt.request.empty() || opt.response.empty() || opt.key.empty()) {
    std::cerr << usage();
    return 2;
  }
  Bytes reqData = readFile(opt.request);
  Bytes respData = readFile(opt.response);
  if (reqData.empty() || respData.empty()) {
    std::cerr << "ERROR: cannot read request/response file\n";
    return 2;
  }
  RequestPolicy requestPolicy;
  requestPolicy.sharedSecret = opt.key;
  ReplayTable replay;
  requestPolicy.replayTable = &replay;
  VerifyReport report = verifyRequestAndResponseBytes(
      ByteSpan(reqData.data(), reqData.size()),
      ByteSpan(respData.data(), respData.size()), requestPolicy);
  if (report.ok) {
    std::cout << "OK: request proofs valid and response recipientNonce/transactionId "
                 "correlate with the request\n";
    return 0;
  }
  std::cerr << "FAIL: " << report.message() << "\n";
  return 1;
}

int cmdUnwrap(const Options& /*opt*/, const std::vector<std::string>& positional) {
  if (positional.size() < 2) {
    std::cerr << usage();
    return 2;
  }
  Bytes cms = readFile(positional[0]);
  if (cms.empty()) {
    std::cerr << "ERROR: cannot read CMS file: " << positional[0] << "\n";
    return 2;
  }
  Result<Bytes> content = extractCmcContent(ByteSpan(cms.data(), cms.size()));
  if (!content.ok()) {
    std::cerr << "UNWRAP FAIL: " << content.error.message() << "\n";
    return 2;
  }
  if (!writeFile(positional[1], *content)) {
    std::cerr << "ERROR: cannot write output file: " << positional[1] << "\n";
    return 2;
  }
  std::cout << "OK: extracted " << content->size() << " CMC content octets to "
            << positional[1] << "\n";
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << usage();
    return 2;
  }
  const std::string command = argv[1];
  Options opt;
  std::vector<std::string> positional;
  if (!parseFlags(argc - 2, argv + 2, opt, positional)) return 2;

  if (command == "dump") return cmdDump(opt, positional);
  if (command == "verify-request") return cmdVerifyRequest(opt);
  if (command == "verify-response") return cmdVerifyResponse(opt);
  if (command == "unwrap") return cmdUnwrap(opt, positional);
  if (command == "--help" || command == "-h" || command == "help") {
    std::cout << usage();
    return 0;
  }
  std::cerr << "unknown command '" << command << "'\n" << usage();
  return 2;
}
