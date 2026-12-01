#include "seccomp_verifier/seccomp_bpf.hpp"

namespace seccomp_verifier {

const std::vector<SyscallInfo> &highRiskSyscalls() {
    // Numbers verified against arch/x86/entry/syscalls/syscall_64.tbl
    // (x86-64) and syscall_32.tbl / the Linux i386 ABI table (int $0x80).
    static const std::vector<SyscallInfo> table = {
        {"execve", 59, 11},
        {"ptrace", 101, 26},
        {"bpf", 321, 357},
        {"mount", 165, 21},
        {"open_by_handle_at", 304, 342},
        {"io_uring_setup", 425, 425},
    };
    return table;
}

std::string x86_64SyscallName(std::uint32_t nr) {
    switch (nr) {
    case 0: return "read";
    case 1: return "write";
    case 2: return "open";
    case 3: return "close";
    case 9: return "mmap";
    case 10: return "mprotect";
    case 11: return "munmap";
    case 12: return "brk";
    case 20: return "writev";
    case 39: return "getpid";
    case 41: return "socket";
    case 42: return "connect";
    case 43: return "accept";
    case 44: return "sendto";
    case 45: return "recvfrom";
    case 49: return "bind";
    case 50: return "listen";
    case 53: return "socketpair";
    case 56: return "clone";
    case 57: return "fork";
    case 58: return "vfork";
    case 59: return "execve";
    case 60: return "exit";
    case 61: return "wait4";
    case 62: return "kill";
    case 72: return "fcntl";
    case 79: return "getcwd";
    case 80: return "chdir";
    case 89: return "readlink";
    case 101: return "ptrace";
    case 107: return "stat";
    case 108: return "fstat";
    case 110: return "getppid";
    case 157: return "prctl";
    case 158: return "arch_prctl";
    case 165: return "mount";
    case 167: return "umount2";
    case 218: return "set_tid_address";
    case 231: return "exit_group";
    case 234: return "tgkill";
    case 257: return "openat";
    case 262: return "newfstatat";
    case 273: return "set_robust_list";
    case 302: return "prlimit64";
    case 303: return "name_to_handle_at";
    case 304: return "open_by_handle_at";
    case 317: return "seccomp";
    case 318: return "getrandom";
    case 319: return "memfd_create";
    case 321: return "bpf";
    case 322: return "execveat";
    case 425: return "io_uring_setup";
    case 426: return "io_uring_enter";
    case 427: return "io_uring_register";
    default: return {};
    }
}

bool Report::hasErrors() const {
    for (const Finding &f : findings) {
        if (f.severity == Severity::Error) {
            return true;
        }
    }
    return false;
}

bool Report::hasCode(FindingCode code) const {
    return first(code) != nullptr;
}

bool Report::hasWarning(FindingCode code) const {
    for (const Finding &f : findings) {
        if (f.code == code && f.severity == Severity::Warning) {
            return true;
        }
    }
    return false;
}

const Finding *Report::first(FindingCode code) const {
    for (const Finding &f : findings) {
        if (f.code == code) {
            return &f;
        }
    }
    return nullptr;
}

std::vector<const Finding *> Report::all(FindingCode code) const {
    std::vector<const Finding *> result;
    for (const Finding &f : findings) {
        if (f.code == code) {
            result.push_back(&f);
        }
    }
    return result;
}

bool Report::accepted() const {
    return structurallyValid && !hasErrors();
}

std::string Report::summary() const {
    std::string text;
    text += "instructions=" + std::to_string(instructionCount);
    text += " structurally_valid=" + std::string(structurallyValid ? "yes" : "no");
    text += " analysis_complete=" + std::string(analysisComplete ? "yes" : "no");
    text += " allow_paths=" + std::to_string(allowPathCount);
    text += " states=" + std::to_string(exploredStates);
    text += " findings=" + std::to_string(findings.size());
    return text;
}

const char *findingCodeName(FindingCode code) {
    switch (code) {
    case FindingCode::None: return "NONE";
    case FindingCode::InputTooShort: return "INPUT_TOO_SHORT";
    case FindingCode::TrailingBytes: return "TRAILING_BYTES";
    case FindingCode::EmptyProgram: return "EMPTY_PROGRAM";
    case FindingCode::TooManyInstructions: return "TOO_MANY_INSTRUCTIONS";
    case FindingCode::IllegalOpcode: return "ILLEGAL_OPCODE";
    case FindingCode::InvalidScratchIndex: return "INVALID_SCRATCH_INDEX";
    case FindingCode::JumpTargetOutOfBounds: return "JUMP_TARGET_OUT_OF_BOUNDS";
    case FindingCode::JumpJaInvalid: return "JUMP_JA_INVALID";
    case FindingCode::PathDoesNotTerminate: return "PATH_DOES_NOT_TERMINATE";
    case FindingCode::AbsLoadMisaligned: return "ABS_LOAD_MISALIGNED";
    case FindingCode::AbsLoadOutOfRange: return "ABS_LOAD_OUT_OF_RANGE";
    case FindingCode::ScratchReadUninitialized:
        return "SCRATCH_READ_UNINITIALIZED";
    case FindingCode::ArchCheckBypass: return "ARCH_CHECK_BYPASS";
    case FindingCode::X32BitBypass: return "X32_BIT_BYPASS";
    case FindingCode::ForbiddenSyscallAllowed:
        return "FORBIDDEN_SYSCALL_ALLOWED";
    case FindingCode::ArgHigh32Unchecked: return "ARG_HIGH32_UNCHECKED";
    case FindingCode::AnalysisIncomplete: return "ANALYSIS_INCOMPLETE";
    }
    return "UNKNOWN";
}

const char *severityName(Severity severity) {
    switch (severity) {
    case Severity::Error: return "ERROR";
    case Severity::Warning: return "WARNING";
    case Severity::Info: return "INFO";
    }
    return "?";
}

} // namespace seccomp_verifier
