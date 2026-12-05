#include "exfat/common.hpp"

namespace exfat {

const char* error_message(Error error) noexcept {
    switch (error) {
    case Error::None:
        return "ok";
    case Error::InvalidArgument:
        return "invalid argument";
    case Error::OutOfRange:
        return "out of range";
    case Error::OutOfSpace:
        return "out of space";
    case Error::BitmapCorrupt:
        return "allocation bitmap corrupt";
    case Error::FatCorrupt:
        return "FAT chain corrupt";
    case Error::ChainCycle:
        return "FAT chain contains a cycle";
    case Error::ChainLengthMismatch:
        return "FAT chain length mismatch";
    case Error::ChecksumMismatch:
        return "directory entry set checksum mismatch";
    case Error::NameHashMismatch:
        return "name hash mismatch";
    case Error::EntryTypeMismatch:
        return "directory entry type mismatch";
    case Error::EntryLayoutMismatch:
        return "directory entry layout mismatch";
    case Error::EntryDeleted:
        return "directory entry set is deleted";
    case Error::NameTooLong:
        return "file name too long";
    case Error::InvalidName:
        return "invalid file name";
    case Error::ValidDataLengthExceedsDataLength:
        return "ValidDataLength exceeds DataLength";
    case Error::NotFound:
        return "not found";
    case Error::AlreadyExists:
        return "already exists";
    case Error::DeviceError:
        return "storage device error";
    case Error::Unsupported:
        return "unsupported";
    }
    return "unknown error";
}

} // namespace exfat
