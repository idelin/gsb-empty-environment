#include "te_integrity.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace te_integrity;

int checks = 0;
int failures = 0;

void check(bool condition, const std::string& expression, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << expression << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

class TempDirectory {
public:
    TempDirectory() {
        const char* environment = std::getenv("TMPDIR");
        fs::path base = environment != nullptr && *environment != '\0'
                            ? fs::path(environment)
                            : fs::current_path();
        if (!base.is_absolute()) {
            base = fs::absolute(base);
        }
        std::error_code error;
        fs::create_directories(base, error);

        const auto ticks =
            std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = base / ("te-integrity-test-" + std::to_string(ticks) + "-" +
                        std::to_string(next_id()));
        fs::create_directories(path_, error);
        if (error) {
            throw std::runtime_error("unable to create test directory: " +
                                     error.message());
        }
    }

    ~TempDirectory() {
        std::error_code error;
        fs::remove_all(path_, error);
    }

    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    const fs::path& path() const { return path_; }

private:
    static int next_id() {
        static int value = 0;
        return value++;
    }

    fs::path path_;
};

void write_text(const fs::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!output) {
        throw std::runtime_error("unable to write test file: " + path.string());
    }
}

void set_mode_0755(const fs::path& path) {
    std::error_code error;
    fs::permissions(path,
                    fs::perms::owner_all |
                        fs::perms::group_read |
                        fs::perms::group_exec |
                        fs::perms::others_read |
                        fs::perms::others_exec,
                    fs::perm_options::replace,
                    error);
    if (error) {
        throw std::runtime_error("unable to set test permissions: " + error.message());
    }
}

std::string quote(const std::string& value) {
    std::string output = "\"";
    for (const char character : value) {
        if (character == '\\' || character == '"') {
            output.push_back('\\');
        }
        output.push_back(character);
    }
    output.push_back('"');
    return output;
}

std::string make_record(const std::string& canonical_path,
                        const std::string& owner,
                        const std::string& group,
                        std::uint16_t mode,
                        std::uint64_t size,
                        const std::string& digest,
                        const std::string& signature = "dGVzdC1zaWc=") {
    std::ostringstream output;
    output << "path=" << quote(canonical_path);
    output << " owner=" << owner;
    output << " group=" << group;
    output << " mode=0" << std::oct << mode << std::dec;
    output << " suid=" << ((mode & 04000u) != 0 ? "1" : "0");
    output << " sgid=" << ((mode & 02000u) != 0 ? "1" : "0");
    output << " size=" << size;
    output << " sha256=" << digest;
    output << " signature=" << signature;
    return output.str();
}

SignatureVerifier accept_signatures() {
    return [](const std::string&, const std::string&) {
        return true;
    };
}

SignatureVerifier reject_signatures() {
    return [](const std::string&, const std::string&) {
        return false;
    };
}

TsdLoadOptions load_options(SignatureVerifier verifier = accept_signatures(),
                            bool allow_untrusted = false) {
    TsdLoadOptions options;
    options.verifier = std::move(verifier);
    options.allow_untrusted = allow_untrusted;
    return options;
}

std::string canonical_for(const fs::path& root, const fs::path& path) {
    std::string canonical;
    Status status = PathGuard(root.string()).resolve(path.string(), true, canonical);
    if (!status.ok()) {
        throw std::runtime_error("unable to canonicalize test path: " +
                                 to_string(status));
    }
    return canonical;
}

FileInspector complete_inspector(std::string owner,
                                 std::string group,
                                 std::uint16_t special_bits = 0) {
    FileInspector standard = make_standard_file_inspector();
    return [standard = std::move(standard),
            owner = std::move(owner),
            group = std::move(group),
            special_bits](const std::string& canonical_path,
                          FileSnapshot& snapshot) {
        Status status = standard(canonical_path, snapshot);
        if (!status.ok()) {
            return status;
        }
        snapshot.owner = owner;
        snapshot.group = group;
        snapshot.owner_known = true;
        snapshot.group_known = true;
        snapshot.special_bits_known = true;
        snapshot.mode = static_cast<std::uint16_t>(
            (snapshot.mode & 0777u) | (special_bits & 07000u));
        return Status::success();
    };
}

void test_sha256_vectors() {
    CHECK(sha256_hex("") ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_hex("abc") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    Sha256 incremental;
    incremental.update("a");
    incremental.update("bc");
    CHECK(incremental.finish_hex() ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    Sha256 million_a;
    const std::string chunk(1000, 'a');
    for (int index = 0; index < 1000; ++index) {
        million_a.update(chunk);
    }
    CHECK(million_a.finish_hex() ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    std::string normalized;
    CHECK(normalize_sha256_hex(
        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD",
        normalized));
    CHECK(normalized ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(!normalize_sha256_hex("xyz", normalized));
    CHECK(constant_time_hex_equal(normalized, normalized));
    CHECK(!constant_time_hex_equal(normalized, std::string(64, '0')));
}

void test_policy_lock() {
    PolicyState policy;
    CHECK(policy.is_enabled(PolicyFlag::CHKEXEC));
    CHECK(policy.is_enabled(PolicyFlag::CHKSHLIB));
    CHECK(policy.is_enabled(PolicyFlag::CHKSCRIPT));
    CHECK(policy.is_enabled(PolicyFlag::STOP_UNTRUSTED));
    CHECK(policy.is_enabled(PolicyFlag::STOP_ON_CHKFAIL));
    CHECK(!policy.is_locked());

    CHECK(policy.disable(PolicyFlag::CHKEXEC).ok());
    CHECK(!policy.is_enabled(PolicyFlag::CHKEXEC));
    CHECK(policy.enable(PolicyFlag::CHKEXEC).ok());

    CHECK(policy.lock().ok());
    CHECK(policy.is_locked());
    CHECK(policy.is_enabled(PolicyFlag::LOCK_KERN_POLICIES));

    Status status = policy.disable(PolicyFlag::CHKEXEC);
    CHECK(!status.ok());
    CHECK(status.code == ErrorCode::PolicyLocked);
    CHECK(!policy.disable(PolicyFlag::CHKSHLIB).ok());
    CHECK(!policy.disable(PolicyFlag::CHKSCRIPT).ok());
    CHECK(!policy.disable(PolicyFlag::STOP_UNTRUSTED).ok());
    CHECK(!policy.disable(PolicyFlag::STOP_ON_CHKFAIL).ok());
    CHECK(!policy.set(PolicyFlag::LOCK_KERN_POLICIES, false).ok());
    CHECK(policy.enable(PolicyFlag::STOP_UNTRUSTED).ok());
    CHECK(policy.lock().ok());

    const PolicySnapshot snapshot = policy.snapshot();
    CHECK(snapshot.locked);
    CHECK(snapshot.enabled(PolicyFlag::CHKEXEC));
    CHECK(snapshot.enabled(PolicyFlag::LOCK_KERN_POLICIES));

    PolicyState prelocked(kSecureDefaultPolicyBits |
                          policy_flag_bits(PolicyFlag::LOCK_KERN_POLICIES));
    CHECK(prelocked.is_locked());
    CHECK(prelocked.is_enabled(PolicyFlag::LOCK_KERN_POLICIES));
    CHECK(!prelocked.disable(PolicyFlag::CHKEXEC).ok());
}

void test_parser_and_signature() {
    TempDirectory temporary;
    const fs::path root = temporary.path() / "root";
    fs::create_directories(root);
    const fs::path file = root / "tool.bin";
    write_text(file, "parser fixture");
    set_mode_0755(file);

    const std::string canonical = canonical_for(root, file);
    const std::string digest = sha256_file_hex(file.string());
    const std::string record = make_record(canonical, "tester", "staff", 0755,
                                           fs::file_size(file), digest);

    bool verifier_called = false;
    std::string captured_payload;
    std::string captured_signature;
    SignatureVerifier verifier = [&](const std::string& payload,
                                     const std::string& signature) {
        verifier_called = true;
        captured_payload = payload;
        captured_signature = signature;
        return true;
    };

    TsdLoadResult parsed =
        TsdParser(PathGuard(root.string())).parse(record, load_options(verifier));
    CHECK(parsed.status.ok());
    CHECK(parsed.entries.size() == 1);
    CHECK(verifier_called);
    CHECK(captured_signature == "dGVzdC1zaWc=");
    CHECK(captured_payload.find("path=" + canonical) != std::string::npos);
    if (parsed.entries.empty()) {
        return;
    }

    const TsdEntry& entry = parsed.entries.front();
    CHECK(entry.path == canonical);
    CHECK(entry.owner == "tester");
    CHECK(entry.group == "staff");
    CHECK(entry.mode == 0755);
    CHECK(!entry.suid);
    CHECK(!entry.sgid);
    CHECK(entry.size == fs::file_size(file));
    CHECK(entry.sha256 == digest);
    CHECK(entry.signature_trusted);

    TsdLoadResult duplicate =
        TsdParser(PathGuard(root.string())).parse(record + "\n" + record,
                                                  load_options());
    CHECK(!duplicate.status.ok());
    CHECK(duplicate.status.code == ErrorCode::DuplicatePath);
    CHECK(duplicate.status.line == 2);

    TsdLoadResult rejected =
        TsdParser(PathGuard(root.string())).parse(record, load_options(reject_signatures()));
    CHECK(!rejected.status.ok());
    CHECK(rejected.status.code == ErrorCode::SignatureRejected);

    TsdLoadResult untrusted =
        TsdParser(PathGuard(root.string()))
            .parse(record, load_options(reject_signatures(), true));
    CHECK(untrusted.status.ok());
    CHECK(untrusted.entries.size() == 1);
    CHECK(!untrusted.entries.front().signature_trusted);

    TsdLoadResult relative =
        TsdParser(PathGuard(root.string()))
            .parse(make_record("../etc/passwd", "tester", "staff", 0755, 10,
                               std::string(64, 'a')),
                   load_options());
    CHECK(!relative.status.ok());
    CHECK(relative.status.code == ErrorCode::PathNotAbsolute);

    TsdLoadResult dotdot =
        TsdParser(PathGuard(root.string()))
            .parse(make_record(root.string() + "/../escape", "tester", "staff",
                               0755, 10, std::string(64, 'a')),
                   load_options());
    CHECK(!dotdot.status.ok());
    CHECK(dotdot.status.code == ErrorCode::PathNotCanonical);

    TsdLoadResult bad_hash =
        TsdParser(PathGuard(root.string()))
            .parse(make_record(canonical, "tester", "staff", 0755,
                               fs::file_size(file), "not-a-digest"),
                   load_options());
    CHECK(!bad_hash.status.ok());
    CHECK(bad_hash.status.code == ErrorCode::InvalidDigest);

    std::string bad_flag_record =
        make_record(canonical, "tester", "staff", 04755, 10,
                    std::string(64, 'a'), "sig");
    const std::size_t suid_position = bad_flag_record.find("suid=1");
    CHECK(suid_position != std::string::npos);
    bad_flag_record.replace(suid_position, 6, "suid=0");
    TsdLoadResult bad_flag =
        TsdParser(PathGuard(root.string()))
            .parse(bad_flag_record, load_options());
    CHECK(!bad_flag.status.ok());
    CHECK(bad_flag.status.code == ErrorCode::InvalidField);

    TsdLoadResult unknown_field =
        TsdParser(PathGuard(root.string()))
            .parse(record + " unknown=1", load_options());
    CHECK(!unknown_field.status.ok());
    CHECK(unknown_field.status.code == ErrorCode::InvalidField);

    const fs::path space_file = root / "name with spaces";
    write_text(space_file, "space");
    const std::string space_canonical = canonical_for(root, space_file);
    TsdLoadResult spaces =
        TsdParser(PathGuard(root.string()))
            .parse(make_record(space_canonical, "tester", "staff", 0644,
                               fs::file_size(space_file),
                               sha256_file_hex(space_file.string())),
                   load_options());
    CHECK(spaces.status.ok());
    CHECK(spaces.entries.size() == 1);
}

void test_path_escapes() {
    TempDirectory temporary;
    const fs::path root = temporary.path() / "root";
    const fs::path outside = temporary.path() / "outside";
    fs::create_directories(root);
    fs::create_directories(outside);

    const fs::path outside_file = outside / "target.bin";
    write_text(outside_file, "outside");

    const fs::path link = root / "escape-link";
    std::error_code error;
    fs::create_symlink(outside_file, link, error);
    CHECK(!error);

    const std::string digest = sha256_file_hex(outside_file.string());
    const std::string record =
        make_record(link.string(), "tester", "staff", 0644,
                    fs::file_size(outside_file), digest);
    TsdLoadResult parsed =
        TsdParser(PathGuard(root.string())).parse(record, load_options());
    CHECK(!parsed.status.ok());
    CHECK(parsed.status.code == ErrorCode::PathEscape ||
          parsed.status.code == ErrorCode::SymlinkDetected);

    TsdLoadResult outside_record =
        TsdParser(PathGuard(root.string()))
            .parse(make_record(outside_file.string(), "tester", "staff", 0644,
                               fs::file_size(outside_file), digest),
                   load_options());
    CHECK(!outside_record.status.ok());
    CHECK(outside_record.status.code == ErrorCode::PathEscape);

    std::string canonical;
    Status status = PathGuard(root.string()).resolve("../outside", true, canonical);
    CHECK(!status.ok());
    CHECK(status.code == ErrorCode::PathNotAbsolute);

    status = PathGuard(root.string()).resolve(root.string() + "//tool", true, canonical);
    CHECK(!status.ok());
    CHECK(status.code == ErrorCode::PathNotCanonical);

    PathGuard trailing_root(root.string() + "/");
    CHECK(trailing_root.status().ok());
    CHECK(trailing_root.lexical_root() == root.string());
}

void test_database_lock_and_rewrite() {
    TempDirectory temporary;
    const fs::path root = temporary.path() / "root";
    fs::create_directories(root);
    const fs::path file = root / "locked.bin";
    write_text(file, "locked fixture");
    set_mode_0755(file);
    const std::string canonical = canonical_for(root, file);
    const std::string digest = sha256_file_hex(file.string());
    const std::string record = make_record(canonical, "tester", "staff", 0755,
                                           fs::file_size(file), digest);

    PolicyState policy;
    TsdDatabase database(policy, root.string());
    TsdLoadResult loaded = database.load_text(record, load_options());
    CHECK(loaded.status.ok());
    CHECK(database.size() == 1);

    TsdEntry entry;
    CHECK(database.lookup(canonical, entry));
    CHECK(entry.signature_trusted);

    TsdLoadResult bad_rewrite =
        database.load_text(record + "\n" + record, load_options());
    CHECK(!bad_rewrite.status.ok());
    CHECK(bad_rewrite.status.code == ErrorCode::DuplicatePath);
    CHECK(database.size() == 1);

    CHECK(policy.lock().ok());

    TsdLoadResult rewrite = database.load_text(record, load_options());
    CHECK(!rewrite.status.ok());
    CHECK(rewrite.status.code == ErrorCode::PolicyLocked);
    CHECK(database.size() == 1);

    Status clear_status = database.clear();
    CHECK(!clear_status.ok());
    CHECK(clear_status.code == ErrorCode::PolicyLocked);
    CHECK(database.size() == 1);

    Status erase_status = database.erase(canonical);
    CHECK(!erase_status.ok());
    CHECK(erase_status.code == ErrorCode::PolicyLocked);
    CHECK(database.lookup(canonical, entry));

    TsdLoadResult locked_file = database.load_file(file.string(), load_options());
    CHECK(!locked_file.status.ok());
    CHECK(locked_file.status.code == ErrorCode::PolicyLocked);
}

void test_runtime_adjudication() {
    TempDirectory temporary;
    const fs::path root = temporary.path() / "root";
    fs::create_directories(root);
    const fs::path program = root / "program.bin";
    write_text(program, "payload-AAA");
    set_mode_0755(program);

    const std::string canonical = canonical_for(root, program);
    const std::string digest = sha256_file_hex(program.string());
    const std::string record = make_record(canonical, "tester", "staff", 0755,
                                           fs::file_size(program), digest);

    PolicyState policy;
    TsdDatabase database(policy, root.string());
    CHECK(database.load_text(record, load_options()).status.ok());

    Adjudicator adjudicator(policy, database,
                            complete_inspector("tester", "staff"));

    Decision decision = adjudicator.adjudicate(AdjudicationOperation::Execute,
                                               program.string());
    CHECK(decision.allowed);
    CHECK(decision.code == ErrorCode::Ok);
    CHECK(decision.canonical_path == canonical);

    decision = adjudicator.adjudicate(
        AdjudicationOperation::LoadSharedLibrary, program.string());
    CHECK(decision.allowed);

    decision = adjudicator.adjudicate(AdjudicationOperation::OpenScript,
                                      program.string());
    CHECK(decision.allowed);

    const fs::path other = root / "not-in-tsd.bin";
    write_text(other, "other");
    decision = adjudicator.adjudicate(AdjudicationOperation::Execute,
                                      other.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::NotInTsd);

    decision = adjudicator.adjudicate(AdjudicationOperation::Execute, "../program");
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::PathNotAbsolute);

    CHECK(policy.disable(PolicyFlag::CHKSHLIB).ok());
    decision = adjudicator.adjudicate(
        AdjudicationOperation::LoadSharedLibrary, other.string());
    CHECK(decision.allowed);
    CHECK(decision.code == ErrorCode::CheckDisabled);
    CHECK(policy.enable(PolicyFlag::CHKSHLIB).ok());

    Adjudicator suid_changed(policy, database,
                             complete_inspector("tester", "staff", 04000));
    decision = suid_changed.adjudicate(AdjudicationOperation::Execute,
                                       program.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::SuidMismatch);

    Adjudicator wrong_owner(policy, database,
                            complete_inspector("intruder", "staff"));
    decision = wrong_owner.adjudicate(AdjudicationOperation::Execute,
                                      program.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::MetadataMismatch);

    Adjudicator incomplete(policy, database, make_standard_file_inspector());
    decision = incomplete.adjudicate(AdjudicationOperation::Execute,
                                     program.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::MetadataUnavailable);

    write_text(program, "payload-BBB");
    CHECK(fs::file_size(program) == fs::file_size(program));
    decision = adjudicator.adjudicate(AdjudicationOperation::Execute,
                                      program.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::DigestMismatch);

    CHECK(policy.lock().ok());
    CHECK(!policy.disable(PolicyFlag::CHKEXEC).ok());
    CHECK(!policy.disable(PolicyFlag::STOP_ON_CHKFAIL).ok());
    decision = adjudicator.adjudicate(AdjudicationOperation::Execute,
                                      program.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::DigestMismatch);
}

void test_untrusted_policy() {
    TempDirectory temporary;
    const fs::path root = temporary.path() / "root";
    fs::create_directories(root);
    const fs::path file = root / "untrusted.bin";
    write_text(file, "untrusted");
    set_mode_0755(file);
    const std::string canonical = canonical_for(root, file);
    const std::string digest = sha256_file_hex(file.string());
    const std::string record = make_record(canonical, "tester", "staff", 0755,
                                           fs::file_size(file), digest);

    PolicyState policy;
    TsdDatabase database(policy, root.string());
    TsdLoadResult loaded =
        database.load_text(record, load_options(reject_signatures(), true));
    CHECK(loaded.status.ok());

    Adjudicator adjudicator(policy, database,
                            complete_inspector("tester", "staff"));
    Decision decision = adjudicator.adjudicate(AdjudicationOperation::Execute,
                                               file.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::Untrusted);

    CHECK(policy.disable(PolicyFlag::STOP_UNTRUSTED).ok());
    decision = adjudicator.adjudicate(AdjudicationOperation::Execute,
                                      file.string());
    CHECK(decision.allowed);
    CHECK(policy.lock().ok());
    CHECK(!policy.disable(PolicyFlag::STOP_UNTRUSTED).ok());
}

void test_symlink_runtime_rejection() {
    TempDirectory temporary;
    const fs::path root = temporary.path() / "root";
    const fs::path outside = temporary.path() / "outside";
    fs::create_directories(root);
    fs::create_directories(outside);
    const fs::path outside_file = outside / "target.bin";
    write_text(outside_file, "outside-runtime");
    const fs::path link = root / "runtime-link";
    std::error_code error;
    fs::create_symlink(outside_file, link, error);
    CHECK(!error);

    PolicyState policy;
    TsdDatabase database(policy, root.string());
    Adjudicator adjudicator(policy, database,
                            complete_inspector("tester", "staff"));
    Decision decision = adjudicator.adjudicate(AdjudicationOperation::Execute,
                                               link.string());
    CHECK(!decision.allowed);
    CHECK(decision.code == ErrorCode::PathEscape ||
          decision.code == ErrorCode::SymlinkDetected);
}

}

int main() {
    try {
        test_sha256_vectors();
        test_policy_lock();
        test_parser_and_signature();
        test_path_escapes();
        test_database_lock_and_rewrite();
        test_runtime_adjudication();
        test_untrusted_policy();
        test_symlink_runtime_rejection();
    } catch (const std::exception& exception) {
        std::cerr << "FAIL uncaught exception: " << exception.what() << '\n';
        return 1;
    }

    if (failures != 0) {
        std::cerr << failures << " of " << checks << " checks failed\n";
        return 1;
    }
    std::cout << "all " << checks << " checks passed\n";
    return 0;
}
