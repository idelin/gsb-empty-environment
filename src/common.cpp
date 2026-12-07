#include "dmrpsync/common.hpp"

namespace dmrpsync {

const char* errorName(Error code) {
    switch (code) {
        case Error::Ok: return "Ok";
        case Error::MalformedLength: return "MalformedLength";
        case Error::BadMagic: return "BadMagic";
        case Error::BadVersion: return "BadVersion";
        case Error::BadCrc: return "BadCrc";
        case Error::UnsupportedAlgorithm: return "UnsupportedAlgorithm";
        case Error::UnknownKeyId: return "UnknownKeyId";
        case Error::BadKeyLength: return "BadKeyLength";
        case Error::FragmentBounds: return "FragmentBounds";
        case Error::FragmentEpoch: return "FragmentEpoch";
        case Error::ReassemblyIncomplete: return "ReassemblyIncomplete";
        case Error::NotSynchronized: return "NotSynchronized";
        case Error::MiStall: return "MiStall";
        case Error::MiReplay: return "MiReplay";
        case Error::MiEvolution: return "MiEvolution";
        case Error::PiMiMismatch: return "PiMiMismatch";
        case Error::Tampered: return "Tampered";
        case Error::InvalidArgument: return "InvalidArgument";
    }
    return "UnknownError";
}

} // namespace dmrpsync
