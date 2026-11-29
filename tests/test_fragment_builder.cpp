#include "mp4_builder.h"

namespace cmaf_test {
namespace {

uint32_t readU32At(const Bytes& data, std::size_t offset) {
    uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
        value = (value << 8) | data[offset + static_cast<std::size_t>(i)];
    }
    return value;
}

void patchU32(Bytes& data, std::size_t offset, uint32_t value) {
    for (int i = 3; i >= 0; --i) {
        data[offset + static_cast<std::size_t>(i)] =
            static_cast<uint8_t>(value & 0xFFu);
        value >>= 8;
    }
}

struct LocatedBox {
    std::size_t begin;
    std::size_t end;
    uint32_t type;
};

std::vector<LocatedBox> locateBoxes(const Bytes& data, std::size_t begin,
                                    std::size_t end) {
    std::vector<LocatedBox> result;
    std::size_t cursor = begin;
    while (cursor < end) {
        uint32_t size = readU32At(data, cursor);
        uint32_t type = readU32At(data, cursor + 4);
        result.push_back({cursor, cursor + size, type});
        cursor += size;
    }
    return result;
}

}  // namespace

BuiltFragment buildFragment(const FragmentSpec& spec) {
    uint8_t iv_size = 8;
    if (!spec.trafs.empty() && spec.trafs.front().tenc.present) {
        iv_size = spec.trafs.front().tenc.per_sample_iv_size;
    }

    Bytes moof_children = makeMfhd(spec.sequence);
    uint64_t total_sample_bytes = 0;
    for (const TrafSpec& traf_spec : spec.trafs) {
        Bytes traf_children = makeTfhd(traf_spec.tfhd);
        for (const TrunSpec& trun_spec : traf_spec.truns) {
            if (trun_spec.present) {
                traf_children += makeTrun(trun_spec);
                for (const TrunSampleSpec& sample : trun_spec.samples) {
                    if ((trun_spec.flags & 0x000200u) != 0) {
                        total_sample_bytes += sample.size;
                    } else if (traf_spec.tfhd.default_sample_size.has_value()) {
                        total_sample_bytes += *traf_spec.tfhd.default_sample_size;
                    }
                }
            }
        }
        if (traf_spec.tenc.present) {
            if (traf_spec.include_schm) {
                traf_children += makeSchm(traf_spec.scheme);
            }
            Bytes schi = box(tag('s', 'c', 'h', 'i'), makeTenc(traf_spec.tenc));
            traf_children += schi;
        }
        if (traf_spec.senc.present) {
            traf_children += makeSenc(traf_spec.senc, iv_size);
        }
        if (traf_spec.saiz.present) {
            uint64_t record_bytes = 0;
            for (const SencSampleSpec& sample : traf_spec.senc.samples) {
                record_bytes += sencRecordSize(sample);
            }
            traf_children += makeSaiz(
                traf_spec.saiz,
                static_cast<uint32_t>(traf_spec.senc.samples.size()),
                record_bytes);
        }
        if (traf_spec.saio.present) {
            traf_children += makeSaio(traf_spec.saio, 0);
        }
        moof_children += box(tag('t', 'r', 'a', 'f'), traf_children);
    }

    Bytes moof = box(tag('m', 'o', 'o', 'f'), moof_children);
    uint64_t moof_size = moof.size();
    uint64_t mdat_payload_begin = moof_size + 8;

    Bytes mdat_payload(static_cast<std::size_t>(total_sample_bytes), 0xAB);
    Bytes mdat = box(tag('m', 'd', 'a', 't'), mdat_payload);

    BuiltFragment built;
    built.bytes = moof + mdat;
    built.layout.moof_begin = 0;
    built.layout.moof_end = moof_size;
    built.layout.mdat_begin = moof_size;
    built.layout.mdat_payload_begin = mdat_payload_begin;
    built.layout.mdat_payload_end = mdat_payload_begin + total_sample_bytes;

    std::vector<LocatedBox> top_boxes =
        locateBoxes(built.bytes, 8, static_cast<std::size_t>(moof_size));
    std::size_t traf_index = 0;
    for (const LocatedBox& traf_box : top_boxes) {
        if (traf_box.type != tag('t', 'r', 'a', 'f')) {
            continue;
        }
        const TrafSpec& traf_spec = spec.trafs[traf_index++];
        std::vector<LocatedBox> traf_children =
            locateBoxes(built.bytes, traf_box.begin + 8, traf_box.end);
        uint64_t trun_cursor = 0;
        for (const LocatedBox& child : traf_children) {
            if (child.type == tag('t', 'r', 'u', 'n')) {
                std::size_t flags_pos = child.begin + 8 + 1;
                uint32_t trun_flags = 0;
                for (std::size_t i = 0; i < 3; ++i) {
                    trun_flags = (trun_flags << 8) | built.bytes[flags_pos + i];
                }
                uint32_t trun_sample_count = readU32At(
                    built.bytes, child.begin + 8 + 4);
                uint64_t this_trun_bytes = 0;
                bool has_per_sample_size = (trun_flags & 0x000200u) != 0;
                if (has_per_sample_size) {
                    std::size_t entry_cursor = child.begin + 8 + 4 + 4;
                    if ((trun_flags & 0x01u) != 0) entry_cursor += 4;
                    if ((trun_flags & 0x04u) != 0) entry_cursor += 4;
                    for (uint32_t s = 0; s < trun_sample_count; ++s) {
                        if ((trun_flags & 0x0100u) != 0) entry_cursor += 4;
                        if ((trun_flags & 0x0200u) != 0) {
                            this_trun_bytes += readU32At(built.bytes, entry_cursor);
                            entry_cursor += 4;
                        }
                        if ((trun_flags & 0x0400u) != 0) entry_cursor += 4;
                        if ((trun_flags & 0x0800u) != 0) entry_cursor += 4;
                    }
                }
                if ((trun_flags & 0x01u) != 0) {
                    std::size_t field_pos = child.begin + 8 + 4 + 4;
                    uint64_t base = built.layout.moof_begin;
                    if (traf_spec.tfhd.base_data_offset.has_value()) {
                        base = *traf_spec.tfhd.base_data_offset;
                    }
                    int32_t relative = static_cast<int32_t>(
                        mdat_payload_begin + trun_cursor - base);
                    patchU32(built.bytes, field_pos,
                             static_cast<uint32_t>(relative));
                    built.layout.data_offset_field_abs = field_pos;
                    built.layout.data_offset_fields.push_back(field_pos);
                }
                if (has_per_sample_size) {
                    trun_cursor += this_trun_bytes;
                } else if (traf_spec.tfhd.default_sample_size.has_value()) {
                    trun_cursor +=
                        static_cast<uint64_t>(trun_sample_count) *
                        (*traf_spec.tfhd.default_sample_size);
                }
            }
            if (child.type == tag('s', 'e', 'n', 'c')) {
                std::size_t records_pos = child.begin + 8 + 4 + 4;
                built.layout.senc_sample_count_field_abs = child.begin + 8 + 4;
                built.layout.senc_records_begin = records_pos;
                std::size_t records_end = records_pos;
                uint32_t senc_flags = 0;
                for (std::size_t i = 0; i < 3; ++i) {
                    senc_flags =
                        (senc_flags << 8) | built.bytes[child.begin + 8 + 1 + i];
                }
                uint32_t count = readU32At(built.bytes, child.begin + 8 + 4);
                for (uint32_t s = 0; s < count; ++s) {
                    records_end += iv_size;
                    if ((senc_flags & 0x02u) != 0) {
                        uint16_t sub_count =
                            static_cast<uint16_t>(
                                built.bytes[records_end] << 8) |
                            built.bytes[records_end + 1];
                        records_end += 2 + static_cast<std::size_t>(sub_count) * 6;
                    }
                }
                built.layout.senc_records_end = records_end;
            }
            if (child.type == tag('s', 'a', 'i', 'z')) {
                built.layout.saiz_first_entry_abs = child.begin + 8 + 4 + 1 + 4;
            }
            if (child.type == tag('s', 'a', 'i', 'o')) {
                std::size_t offset_field =
                    child.begin + 8 + 4 + 4;
                built.layout.saio_offset_field_abs = offset_field;
                if (built.bytes[child.begin + 8] == 0) {
                    patchU32(built.bytes, offset_field,
                             static_cast<uint32_t>(
                                 built.layout.senc_records_begin));
                } else {
                    uint64_t value = built.layout.senc_records_begin;
                    for (int i = 7; i >= 0; --i) {
                        built.bytes[offset_field + static_cast<std::size_t>(i)] =
                            static_cast<uint8_t>(value & 0xFFu);
                        value >>= 8;
                    }
                }
            }
        }
    }

    return built;
}

}  // namespace cmaf_test
