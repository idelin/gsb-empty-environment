#include "bitlocker/bitlocker.hpp"

#include "internal.hpp"

#include <utility>

namespace bitlocker {

namespace {

bool isContainerValueType(std::uint16_t value_type) {
    return value_type == static_cast<std::uint16_t>(ValueType::Vmk);
}

Status parseDatumList(ByteView region,
                      std::size_t base_offset,
                      std::size_t depth,
                      const ParseOptions& options,
                      std::vector<Datum>& entries,
                      std::string* error) {
    std::size_t position = 0;
    while (position < region.size) {
        if (region.size - position < kDatumHeaderSize) {
            return detail::fail(Status::TrailingBytes, error,
                                "trailing bytes remain after the final Datum");
        }

        const std::uint8_t* header = region.data + position;
        const std::uint16_t datum_size = detail::readLe16(header);
        const std::uint16_t entry_type = detail::readLe16(header + 2);
        const std::uint16_t value_type = detail::readLe16(header + 4);
        const std::uint16_t error_status = detail::readLe16(header + 6);

        if (datum_size < kDatumHeaderSize) {
            return detail::fail(Status::DatumSizeBelowHeader, error,
                                "DatumSize is smaller than the 8-byte header");
        }
        if (!detail::rangeFits(position, datum_size, region.size)) {
            return detail::fail(Status::DatumOutOfBounds, error,
                                "Datum extends beyond its enclosing byte region");
        }

        Datum datum;
        datum.datum_size = datum_size;
        datum.entry_type = entry_type;
        datum.value_type = value_type;
        datum.error_status = error_status;
        datum.header_offset_in_copy = base_offset + position;
        datum.value_offset_in_copy = base_offset + position + kDatumHeaderSize;
        datum.value.assign(header + kDatumHeaderSize, header + datum_size);

        if (isContainerValueType(value_type)) {
            if (depth + 1 > options.max_nesting_depth) {
                return detail::fail(Status::NestingTooDeep, error,
                                    "nested Datum depth exceeds configured limit");
            }
            if (datum.value.size() < kProtectionIdSize) {
                return detail::fail(Status::MalformedDatumValue, error,
                                    "VMK container is shorter than its ProtectionID");
            }
            const ByteView child_region(datum.value.data() + kProtectionIdSize,
                                        datum.value.size() - kProtectionIdSize);
            const Status child_status = parseDatumList(
                child_region,
                datum.value_offset_in_copy + kProtectionIdSize,
                depth + 1,
                options,
                datum.children,
                error);
            if (child_status != Status::Ok) {
                return child_status;
            }
        }

        entries.push_back(std::move(datum));
        position += datum_size;
    }

    return Status::Ok;
}

const Datum* findInSubtree(const Datum& root, ValueType value_type, bool include_root) {
    if (include_root && root.value_type == static_cast<std::uint16_t>(value_type)) {
        return &root;
    }
    for (const Datum& child : root.children) {
        if (const Datum* found = findInSubtree(child, value_type, true)) {
            return found;
        }
    }
    return nullptr;
}

}  // namespace

Status BitlockerMetadata::parseDatumTree(ByteView datum_region,
                                         DatumTree& tree,
                                         const ParseOptions& options,
                                         std::string* error) const {
    tree = DatumTree{};
    if (datum_region.data == nullptr && datum_region.size != 0) {
        return detail::fail(Status::InvalidArgument, error,
                            "Datum region has a null pointer");
    }
    if (options.max_nesting_depth > 1024) {
        return detail::fail(Status::InvalidArgument, error,
                            "nesting limit is unreasonably large");
    }
    return parseDatumList(datum_region, 0, 0, options, tree.entries, error);
}

const Datum* detail::findDatumByValueType(const Datum& datum, ValueType value_type) {
    return findInSubtree(datum, value_type, true);
}

const Datum* detail::findDescendantByValueType(const Datum& root,
                                               ValueType value_type) {
    return findInSubtree(root, value_type, false);
}

}  // namespace bitlocker
