#include "detail.h"

#include <algorithm>
#include <array>

namespace cmaf_audit::detail {

void fail(AuditErrorCode code, const std::string& message) {
    throw AuditException(code, message, 0, false);
}

void failAt(AuditErrorCode code, const std::string& message, uint64_t offset) {
    throw AuditException(code, message, offset, true);
}

uint64_t checkedAdd64(uint64_t a, uint64_t b, AuditErrorCode code, const std::string& what) {
    if (b > UINT64_MAX - a) {
        fail(code, what + ": 64-bit addition overflow");
    }
    return a + b;
}

uint64_t signedAdd(uint64_t base, int32_t offset, AuditErrorCode code, const std::string& what) {
    if (offset >= 0) {
        return checkedAdd64(base, static_cast<uint64_t>(offset), code, what);
    }
    uint64_t magnitude = static_cast<uint64_t>(0 - static_cast<int64_t>(offset));
    if (magnitude > base) {
        fail(code, what + ": signed offset underflow");
    }
    return base - magnitude;
}

namespace {

constexpr std::array<uint32_t, 13> kContainerBoxes = {
    fourcc('m', 'o', 'o', 'v'), fourcc('m', 'o', 'o', 'f'),
    fourcc('t', 'r', 'a', 'f'), fourcc('m', 'f', 'r', 'a'),
    fourcc('s', 'k', 'i', 'p'), fourcc('e', 'd', 't', 's'),
    fourcc('d', 'i', 'n', 'f'), fourcc('s', 't', 'b', 'l'),
    fourcc('m', 'i', 'n', 'f'), fourcc('s', 'c', 'h', 'i'),
    fourcc('s', 'i', 'n', 'f'), fourcc('s', 't', 's', 'd'),
    fourcc('e', 'n', 'c', 'v')};

bool isContainer(uint32_t type) {
    return std::find(kContainerBoxes.begin(), kContainerBoxes.end(), type) !=
           kContainerBoxes.end();
}

Box parseOneBox(const uint8_t* begin, const uint8_t* end, uint64_t base) {
    if (static_cast<std::size_t>(end - begin) < 8) {
        failAt(AuditErrorCode::kBoxTruncated, "box header truncated", base);
    }

    ByteReader header(begin, end, base);
    uint32_t small_size = header.u32();
    uint32_t type = header.u32();

    uint64_t box_size = 0;
    uint64_t header_size = 8;
    if (small_size == 1) {
        if (static_cast<std::size_t>(end - begin) < 16) {
            failAt(AuditErrorCode::kBoxTruncated, "64-bit box header truncated", base);
        }
        box_size = header.u64();
        header_size = 16;
    } else if (small_size == 0) {
        box_size = static_cast<uint64_t>(end - begin);
    } else {
        box_size = small_size;
    }

    if (small_size == 1 && box_size < 16) {
        failAt(AuditErrorCode::kInvalidLargeSize,
               "64-bit box size must be at least 16", base);
    }
    if (small_size >= 2 && box_size < 8) {
        failAt(AuditErrorCode::kBoxSizeTooSmall,
               "box size smaller than 8-byte header", base);
    }
    if (box_size > static_cast<uint64_t>(end - begin)) {
        failAt(AuditErrorCode::kBoxTruncated, "box payload truncated", base);
    }

    Box box;
    box.type = type;
    box.begin = base;
    box.end = checkedAdd64(base, box_size, AuditErrorCode::kBoxTruncated, "box end");
    box.content_begin = base + header_size;
    box.content_end = box.end;

    const uint8_t* content_ptr = begin + header_size;
    const uint8_t* box_end = begin + static_cast<std::size_t>(box_size);

    if (isContainer(type)) {
        uint64_t cursor = box.content_begin;
        const uint8_t* child_ptr = content_ptr;
        while (child_ptr < box_end) {
            Box child = parseOneBox(child_ptr, box_end, cursor);
            child_ptr += (child.end - child.begin);
            cursor = child.end;
            box.children.push_back(std::move(child));
        }
    }

    return box;
}

}  // namespace

std::vector<Box> parseTopLevel(const uint8_t* data, std::size_t size, uint64_t base_offset) {
    std::vector<Box> boxes;
    const uint8_t* ptr = data;
    const uint8_t* end = data + size;
    uint64_t cursor = base_offset;
    while (ptr < end) {
        Box box = parseOneBox(ptr, end, cursor);
        ptr += (box.end - box.begin);
        cursor = box.end;
        boxes.push_back(std::move(box));
    }
    return boxes;
}

}  // namespace cmaf_audit::detail
