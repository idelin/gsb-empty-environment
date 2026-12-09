#include "stdf4/fast.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

namespace stdf4::fast {

Handler::~Handler() = default;

namespace {

std::uint16_t load_u16(const std::uint8_t* p, Endian endian) {
    if (endian == Endian::Big) {
        return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
    }
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[0]) |
                                      (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t load_u32(const std::uint8_t* p, Endian endian) {
    if (endian == Endian::Big) {
        return (static_cast<std::uint32_t>(p[0]) << 24) |
               (static_cast<std::uint32_t>(p[1]) << 16) |
               (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
    }
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t load_u64(const std::uint8_t* p, Endian endian) {
    std::uint64_t value = 0;
    if (endian == Endian::Big) {
        for (int i = 0; i < 8; ++i) value = (value << 8) | p[i];
    } else {
        for (int i = 7; i >= 0; --i) value = (value << 8) | p[i];
    }
    return value;
}

std::string_view record_name(std::uint8_t type, std::uint8_t subtype) {
    const std::uint32_t key = (static_cast<std::uint32_t>(type) << 8) | subtype;
    switch (key) {
        case 0x000A: return "FAR";
        case 0x0014: return "ATR";
        case 0x001E: return "VUR";
        case 0x010A: return "MIR";
        case 0x0114: return "MRR";
        case 0x0128: return "HBR";
        case 0x0132: return "SBR";
        case 0x020A: return "WIR";
        case 0x0214: return "WRR";
        case 0x021E: return "WCR";
        case 0x050A: return "PIR";
        case 0x0514: return "PRR";
        case 0x0F0A: return "PTR";
        case 0x0F0F: return "MPR";
        case 0x0F14: return "FTR";
        case 0x320A: return "GDR";
        case 0x321E: return "DTR";
        default: return "UNKNOWN";
    }
}

class Reader {
public:
    Reader(const std::uint8_t* body, std::size_t body_size, std::uint64_t body_offset,
           Endian endian, ParseError& error)
        : body_(body), body_size_(body_size), body_offset_(body_offset),
          endian_(endian), error_(error) {}

    std::size_t pos() const noexcept { return pos_; }
    std::size_t size() const noexcept { return body_size_; }
    std::uint64_t current_offset() const noexcept { return body_offset_ + pos_; }
    Endian endian() const noexcept { return endian_; }
    const std::uint8_t* data() const noexcept { return body_; }

    bool fail(ErrorCode code, std::uint64_t offset, std::string message) {
        if (!error_) {
            error_ = ParseError{code, offset, error_category(code), std::move(message)};
        }
        return false;
    }

    bool need(std::size_t count) {
        if (count > body_size_ - pos_) {
            return fail(ErrorCode::RecordLengthMismatch, current_offset(),
                        "field extends beyond declared REC_LEN");
        }
        return true;
    }

    bool u8(std::uint8_t& value) {
        if (!need(1)) return false;
        value = body_[pos_++];
        return true;
    }
    bool u16(std::uint16_t& value) {
        if (!need(2)) return false;
        value = load_u16(body_ + pos_, endian_);
        pos_ += 2;
        return true;
    }
    bool u32(std::uint32_t& value) {
        if (!need(4)) return false;
        value = load_u32(body_ + pos_, endian_);
        pos_ += 4;
        return true;
    }
    bool u64(std::uint64_t& value) {
        if (!need(8)) return false;
        value = load_u64(body_ + pos_, endian_);
        pos_ += 8;
        return true;
    }
    bool i8(std::int8_t& value) { std::uint8_t raw; if (!u8(raw)) return false; value = static_cast<std::int8_t>(raw); return true; }
    bool i16(std::int16_t& value) { std::uint16_t raw; if (!u16(raw)) return false; value = static_cast<std::int16_t>(raw); return true; }
    bool i32(std::int32_t& value) { std::uint32_t raw; if (!u32(raw)) return false; value = static_cast<std::int32_t>(raw); return true; }
    bool i64(std::int64_t& value) { std::uint64_t raw; if (!u64(raw)) return false; value = static_cast<std::int64_t>(raw); return true; }

    bool r4(double& value) {
        std::uint32_t bits;
        if (!u32(bits)) return false;
        float single;
        std::memcpy(&single, &bits, sizeof(single));
        value = static_cast<double>(single);
        return true;
    }
    bool r8(double& value) {
        std::uint64_t bits;
        if (!u64(bits)) return false;
        double real;
        std::memcpy(&real, &bits, sizeof(real));
        value = real;
        return true;
    }

    bool span(std::size_t count, BytesView& output) {
        if (!need(count)) return false;
        output.data = body_ + pos_;
        output.size = count;
        pos_ += count;
        return true;
    }

private:
    const std::uint8_t* body_;
    std::size_t body_size_;
    std::uint64_t body_offset_;
    Endian endian_;
    std::size_t pos_ = 0;
    ParseError& error_;
};

class Decoder {
public:
    Decoder(const std::uint8_t* body, std::size_t body_size, RecordView& record,
            Handler& handler, ParseError& error, const Options& options)
        : reader_(body, body_size, record.header.body_offset, record.endian, error),
          record_(record), handler_(handler), options_(options) {}

    bool decode() {
        const std::uint32_t key =
            (static_cast<std::uint32_t>(record_.header.type) << 8) | record_.header.subtype;
        bool ok = true;
        switch (key) {
            case 0x000A: ok = decode_far(); break;
            case 0x0014: ok = emit_u("MOD_TIM", DataType::U4, 4) && emit_cn("CMD_LINE"); break;
            case 0x001E: ok = emit_cn("UPD_NAM"); break;
            case 0x010A: ok = decode_mir(); break;
            case 0x0114: ok = emit_u("FINISH_T", DataType::U4, 4) &&
                              emit_fixed_char("DISP_COD", 1) && emit_cn("USR_DESC") &&
                              emit_cn("EXC_DESC"); break;
            case 0x0128: ok = decode_bin(true); break;
            case 0x0132: ok = decode_bin(false); break;
            case 0x020A: ok = emit_u("HEAD_NUM", DataType::U1, 1) &&
                             emit_u("SITE_GRP", DataType::U1, 1) &&
                             emit_u("START_T", DataType::U4, 4) && emit_cn("WAFER_ID"); break;
            case 0x0214: ok = decode_wrr(); break;
            case 0x050A: ok = emit_u("HEAD_NUM", DataType::U1, 1) &&
                             emit_u("SITE_NUM", DataType::U1, 1); break;
            case 0x0514: ok = decode_prr(); break;
            case 0x0F0A: ok = decode_ptr(); break;
            case 0x0F0F: ok = decode_mpr(); break;
            case 0x320A: ok = decode_gdr(); break;
            case 0x321E: ok = emit_cn("TEXT_DAT"); break;
            default: ok = decode_raw(); break;
        }
        if (!ok) return false;
        if (reader_.pos() != reader_.size()) {
            return reader_.fail(ErrorCode::RecordLengthMismatch, reader_.current_offset(),
                                "decoded field length does not match REC_LEN");
        }
        return true;
    }

private:
    Reader reader_;
    RecordView& record_;
    Handler& handler_;
    const Options& options_;

    bool deliver(FieldView& field) {
        field.field_index = record_.field_count++;
        field.record_type = record_.header.type;
        field.record_subtype = record_.header.subtype;
        if (field.name == "HEAD_NUM") {
            record_.head_num = static_cast<std::uint8_t>(field.uinteger);
            record_.has_head_num = true;
        } else if (field.name == "SITE_NUM") {
            record_.site_num = static_cast<std::uint8_t>(field.uinteger);
            record_.has_site_num = true;
        } else if (field.name == "SITE_GRP") {
            record_.site_group = static_cast<std::uint8_t>(field.uinteger);
            record_.has_site_group = true;
        }
        if (options_.emit_field_events) {
            handler_.on_field(field);
        }
        return true;
    }

    bool emit_u_value(std::string_view name, DataType type, int width, std::uint64_t value) {
        FieldView field;
        field.name = name;
        field.type = type;
        field.offset = reader_.current_offset() - static_cast<std::uint64_t>(width);
        field.uinteger = value;
        field.encoded_size = static_cast<std::uint32_t>(width);
        return deliver(field);
    }

    bool emit_u(std::string_view name, DataType type, int width) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = type;
        field.offset = reader_.current_offset();
        if (width == 1) { std::uint8_t value; if (!reader_.u8(value)) return false; field.uinteger = value; }
        else if (width == 2) { std::uint16_t value; if (!reader_.u16(value)) return false; field.uinteger = value; }
        else if (width == 4) { std::uint32_t value; if (!reader_.u32(value)) return false; field.uinteger = value; }
        else { std::uint64_t value; if (!reader_.u64(value)) return false; field.uinteger = value; }
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_i(std::string_view name, DataType type, int width) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = type;
        field.offset = reader_.current_offset();
        if (width == 1) { std::int8_t value; if (!reader_.i8(value)) return false; field.sinteger = value; }
        else if (width == 2) { std::int16_t value; if (!reader_.i16(value)) return false; field.sinteger = value; }
        else if (width == 4) { std::int32_t value; if (!reader_.i32(value)) return false; field.sinteger = value; }
        else { std::int64_t value; if (!reader_.i64(value)) return false; field.sinteger = value; }
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_r(std::string_view name, DataType type, int width) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = type;
        field.offset = reader_.current_offset();
        if (width == 4) { if (!reader_.r4(field.real)) return false; }
        else { if (!reader_.r8(field.real)) return false; }
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_fixed_bytes(std::string_view name, std::size_t width) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = DataType::Binary;
        field.offset = reader_.current_offset();
        if (!reader_.span(width, field.bytes)) return false;
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_fixed_char(std::string_view name, std::size_t width) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = DataType::FixedChar;
        field.offset = reader_.current_offset();
        if (!reader_.span(width, field.bytes)) return false;
        field.text = std::string_view(reinterpret_cast<const char*>(field.bytes.data), field.bytes.size);
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_cn(std::string_view name) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = DataType::VariableChar;
        field.offset = reader_.current_offset();
        std::uint8_t length;
        if (!reader_.u8(length)) return false;
        if (!reader_.span(length, field.bytes)) return false;
        field.text = std::string_view(reinterpret_cast<const char*>(field.bytes.data), field.bytes.size);
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_bn(std::string_view name) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = DataType::VariableBytes;
        field.offset = reader_.current_offset();
        std::uint8_t length;
        if (!reader_.u8(length)) return false;
        if (!reader_.span(length, field.bytes)) return false;
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_dn(std::string_view name) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = DataType::BitFieldD;
        field.offset = reader_.current_offset();
        std::uint16_t bit_count;
        if (!reader_.u16(bit_count)) return false;
        field.bits.bit_count = bit_count;
        const std::size_t byte_count = (static_cast<std::size_t>(bit_count) + 7u) / 8u;
        if (!reader_.span(byte_count, field.bits.packed)) return false;
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_nibbles(std::string_view name, std::uint16_t count) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = DataType::NibbleArray;
        field.offset = reader_.current_offset();
        field.nibbles.count = count;
        const std::size_t packed_count = (static_cast<std::size_t>(count) + 1u) / 2u;
        if (!reader_.span(packed_count, field.nibbles.packed)) return false;
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_u_array(std::string_view name, DataType type, std::uint16_t count, int width) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = type;
        field.offset = reader_.current_offset();
        field.array.element_type = type;
        field.array.count = count;
        field.array.element_width = static_cast<std::uint8_t>(width);
        field.array.endian = reader_.endian();
        if (!reader_.span(static_cast<std::size_t>(count) * width, field.array.raw)) return false;
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool emit_r_array(std::string_view name, DataType type, std::uint16_t count, int width) {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = name;
        field.type = type;
        field.offset = reader_.current_offset();
        field.array.element_type = type;
        field.array.count = count;
        field.array.element_width = static_cast<std::uint8_t>(width);
        field.array.endian = reader_.endian();
        if (!reader_.span(static_cast<std::size_t>(count) * width, field.array.raw)) return false;
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }

    bool decode_far() {
        if (!emit_u("CPU_TYPE", DataType::U1, 1)) return false;
        std::uint8_t version = 0;
        if (!reader_.u8(version)) return false;
        if (!emit_u_value("STDF_VER", DataType::U1, 1, version)) return false;
        if (options_.require_stdf_v4 && version != 4) {
            return reader_.fail(ErrorCode::InvalidFirstRecord,
                                record_.header.body_offset + 1,
                                "first FAR record must identify STDF version 4");
        }
        return true;
    }

    bool decode_mir() {
        return emit_u("SETUP_T", DataType::U4, 4) &&
               emit_u("START_T", DataType::U4, 4) &&
               emit_u("STAT_NUM", DataType::U1, 1) &&
               emit_fixed_char("MODE_COD", 1) &&
               emit_fixed_char("RTST_COD", 1) &&
               emit_fixed_char("PROT_COD", 1) &&
               emit_u("BURN_TIM", DataType::U2, 2) &&
               emit_fixed_char("CMOD_COD", 1) &&
               emit_cn("LOT_ID") && emit_cn("PART_TYP") && emit_cn("NODE_NAM") &&
               emit_cn("TSTR_TYP") && emit_cn("JOB_NAM") && emit_cn("JOB_REV") &&
               emit_cn("SBLOT_ID") && emit_cn("OPER_NAM") && emit_cn("EXEC_TYP") &&
               emit_cn("EXEC_VER") && emit_cn("TEST_COD") &&
               emit_r("TST_TEMP", DataType::R4, 4) &&
               emit_cn("USER_TXT") && emit_cn("AUX_FILE") && emit_cn("PKG_TYP") &&
               emit_cn("FAMLY_ID") && emit_cn("DATE_COD") && emit_cn("FACIL_ID") &&
               emit_cn("FLOOR_ID") && emit_cn("PROC_ID") && emit_cn("OPER_FRQ") &&
               emit_cn("SPEC_NAM") && emit_cn("SPEC_VER") && emit_cn("FLOW_ID") &&
               emit_cn("SETUP_ID") && emit_cn("DSRC_ID") && emit_cn("DUT_REV");
    }

    bool decode_bin(bool hardware) {
        return emit_u("HEAD_NUM", DataType::U1, 1) &&
               emit_u("SITE_NUM", DataType::U1, 1) &&
               emit_u(hardware ? "HBIN_NUM" : "SBIN_NUM", DataType::U2, 2) &&
               emit_u(hardware ? "HBIN_CNT" : "SBIN_CNT", DataType::U4, 4) &&
               emit_fixed_char(hardware ? "HBIN_PF" : "SBIN_PF", 1) &&
               emit_cn(hardware ? "HBIN_NAM" : "SBIN_NAM");
    }

    bool decode_wrr() {
        return emit_u("HEAD_NUM", DataType::U1, 1) &&
               emit_u("SITE_GRP", DataType::U1, 1) &&
               emit_u("FINISH_T", DataType::U4, 4) &&
               emit_u("PART_CNT", DataType::U4, 4) &&
               emit_u("RTST_CNT", DataType::U4, 4) &&
               emit_u("ABRT_CNT", DataType::U4, 4) &&
               emit_u("GOOD_CNT", DataType::U4, 4) &&
               emit_u("FUNC_CNT", DataType::U4, 4) &&
               emit_cn("WAFER_ID") && emit_cn("FABWF_ID") && emit_cn("FRAME_ID") &&
               emit_cn("MASK_ID") && emit_cn("USR_DESC") && emit_cn("EXC_DESC");
    }

    bool decode_prr() {
        return emit_u("HEAD_NUM", DataType::U1, 1) &&
               emit_u("SITE_NUM", DataType::U1, 1) &&
               emit_fixed_bytes("PART_FLG", 1) &&
               emit_u("NUM_TEST", DataType::U2, 2) &&
               emit_u("HARD_BIN", DataType::U2, 2) &&
               emit_u("SOFT_BIN", DataType::U2, 2) &&
               emit_i("X_COORD", DataType::I2, 2) &&
               emit_i("Y_COORD", DataType::I2, 2) &&
               emit_u("TEST_T", DataType::U4, 4) &&
               emit_cn("PART_ID") && emit_cn("PART_TXT") && emit_bn("PART_FIX");
    }

    bool decode_ptr() {
        return emit_u("HEAD_NUM", DataType::U1, 1) &&
               emit_u("SITE_NUM", DataType::U1, 1) &&
               emit_u("TEST_NUM", DataType::U4, 4) &&
               emit_fixed_bytes("TEST_FLG", 1) &&
               emit_fixed_bytes("PARM_FLG", 1) &&
               emit_r("RESULT", DataType::R4, 4) &&
               emit_cn("TEST_TXT") && emit_cn("ALARM_ID") &&
               emit_fixed_bytes("OPT_FLAG", 1) &&
               emit_i("RES_SCAL", DataType::I1, 1) &&
               emit_i("LLM_SCAL", DataType::I1, 1) &&
               emit_i("HLM_SCAL", DataType::I1, 1) &&
               emit_r("LO_LIMIT", DataType::R4, 4) &&
               emit_r("HI_LIMIT", DataType::R4, 4) &&
               emit_cn("UNITS") && emit_cn("C_RESFMT") && emit_cn("C_LLMFMT") &&
               emit_cn("C_HLMFMT") && emit_r("LO_SPEC", DataType::R4, 4) &&
               emit_r("HI_SPEC", DataType::R4, 4);
    }

    bool decode_mpr() {
        if (!emit_u("TEST_NUM", DataType::U4, 4)) return false;
        if (!emit_u("HEAD_NUM", DataType::U1, 1)) return false;
        if (!emit_u("SITE_NUM", DataType::U1, 1)) return false;
        if (!emit_fixed_bytes("TEST_FLG", 1)) return false;
        if (!emit_fixed_bytes("PARM_FLG", 1)) return false;
        std::uint16_t status_count = 0;
        std::uint16_t result_count = 0;
        if (!reader_.u16(status_count)) return false;
        if (!emit_u_value("RTN_ICNT", DataType::U2, 2, status_count)) return false;
        if (!reader_.u16(result_count)) return false;
        if (!emit_u_value("RSLT_CNT", DataType::U2, 2, result_count)) return false;
        if (!emit_nibbles("RTN_STAT", status_count)) return false;
        if (!emit_r_array("RTN_RSLT", DataType::R4Array, result_count, 4)) return false;
        return emit_cn("TEST_TXT") && emit_cn("ALARM_ID") &&
               emit_fixed_bytes("OPT_FLAG", 1) &&
               emit_i("RES_SCAL", DataType::I1, 1) &&
               emit_i("LLM_SCAL", DataType::I1, 1) &&
               emit_i("HLM_SCAL", DataType::I1, 1) &&
               emit_r("LO_LIMIT", DataType::R4, 4) &&
               emit_r("HI_LIMIT", DataType::R4, 4) &&
               emit_r("START_IN", DataType::R4, 4) &&
               emit_r("INCR_IN", DataType::R4, 4) &&
               emit_i("RTN_SCL", DataType::I1, 1) &&
               emit_cn("UNITS") && emit_cn("C_RESFMT") && emit_cn("C_LLMFMT") &&
               emit_cn("C_HLMFMT") && emit_r("LO_SPEC", DataType::R4, 4) &&
               emit_r("HI_SPEC", DataType::R4, 4);
    }

    bool known_variant(std::uint8_t code) { return code <= 8 || (code >= 10 && code <= 13); }

    bool decode_gdr() {
        std::uint16_t count = 0;
        if (!reader_.u16(count)) return false;
        if (!emit_u_value("FLD_CNT", DataType::U2, 2, count)) return false;
        for (std::uint16_t i = 0; i < count; ++i) {
            const std::uint64_t code_offset = reader_.current_offset();
            std::uint8_t code;
            if (!reader_.u8(code)) return false;
            if (!known_variant(code)) {
                return reader_.fail(ErrorCode::InvalidVariantType, code_offset,
                                    "unknown STDF V*n/GDR type code");
            }
            FieldView field;
            field.name = "GEN_DATA";
            field.offset = code_offset;
            field.variant_code = code;
            switch (code) {
                case 0: field.type = DataType::ZeroBytes; break;
                case 1: field.type = DataType::U1; { std::uint8_t v; if (!reader_.u8(v)) return false; field.uinteger = v; break; }
                case 2: field.type = DataType::U2; { std::uint16_t v; if (!reader_.u16(v)) return false; field.uinteger = v; break; }
                case 3: field.type = DataType::U4; { std::uint32_t v; if (!reader_.u32(v)) return false; field.uinteger = v; break; }
                case 4: field.type = DataType::I1; { std::int8_t v; if (!reader_.i8(v)) return false; field.sinteger = v; break; }
                case 5: field.type = DataType::I2; { std::int16_t v; if (!reader_.i16(v)) return false; field.sinteger = v; break; }
                case 6: field.type = DataType::I4; { std::int32_t v; if (!reader_.i32(v)) return false; field.sinteger = v; break; }
                case 7: field.type = DataType::R4; field.type = DataType::R4; if (!reader_.r4(field.real)) return false; break;
                case 8: field.type = DataType::R8; if (!reader_.r8(field.real)) return false; break;
                case 10: {
                    field.type = DataType::VariableChar;
                    std::uint8_t length;
                    if (!reader_.u8(length)) return false;
                    if (!reader_.span(length, field.bytes)) return false;
                    field.text = std::string_view(reinterpret_cast<const char*>(field.bytes.data), field.bytes.size);
                    break;
                }
                case 11:
                    field.type = DataType::VariableBytes;
                    {
                        std::uint8_t length;
                        if (!reader_.u8(length)) return false;
                        if (!reader_.span(length, field.bytes)) return false;
                    }
                    break;
                case 12:
                    field.type = DataType::BitFieldD;
                    if (!emit_direct_dn(field.bits)) return false;
                    break;
                case 13: {
                    field.type = DataType::Nibble;
                    std::uint8_t raw;
                    if (!reader_.u8(raw)) return false;
                    field.uinteger = raw & 0x0F;
                    field.bytes.data = reader_.data() + reader_.pos() - 1;
                    field.bytes.size = 1;
                    break;
                }
            }
            field.encoded_size = static_cast<std::uint32_t>(reader_.current_offset() - code_offset);
            if (!deliver(field)) return false;
        }
        return true;
    }

    bool emit_direct_dn(BitView& bits) {
        std::uint16_t bit_count;
        if (!reader_.u16(bit_count)) return false;
        bits.bit_count = bit_count;
        const std::size_t byte_count = (static_cast<std::size_t>(bit_count) + 7u) / 8u;
        return reader_.span(byte_count, bits.packed);
    }

    bool decode_raw() {
        const std::size_t start = reader_.pos();
        FieldView field;
        field.name = "RAW_BODY";
        field.type = DataType::Binary;
        field.offset = reader_.current_offset();
        if (!reader_.span(reader_.size(), field.bytes)) return false;
        field.encoded_size = static_cast<std::uint32_t>(reader_.pos() - start);
        return deliver(field);
    }
};

}  // namespace

std::uint64_t ArrayView::uint_at(std::size_t index) const noexcept {
    const std::uint8_t* pointer = raw.data + index * element_width;
    if (element_width == 1) return pointer[0];
    if (element_width == 2) return load_u16(pointer, endian);
    if (element_width == 4) return load_u32(pointer, endian);
    return load_u64(pointer, endian);
}

std::int64_t ArrayView::int_at(std::size_t index) const noexcept {
    return static_cast<std::int64_t>(uint_at(index));
}

double ArrayView::real_at(std::size_t index) const noexcept {
    const std::uint8_t* pointer = raw.data + index * element_width;
    if (element_width == 4) {
        const std::uint32_t bits = load_u32(pointer, endian);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return static_cast<double>(value);
    }
    const std::uint64_t bits = load_u64(pointer, endian);
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

struct Parser::Impl {
    enum class Stage { Header, FirstBootstrap, Body };

    Handler& handler;
    Options options;
    ParseError error;
    bool failed = false;
    bool finished = false;
    std::uint64_t bytes_accepted_count = 0;
    std::uint64_t records_emitted_count = 0;
    Endian endian = Endian::Little;
    bool endian_known = false;
    Stage stage = Stage::Header;
    std::array<std::uint8_t, 4> header{};
    std::size_t header_have = 0;
    std::uint64_t header_offset = 0;
    std::uint16_t body_length = 0;
    std::uint64_t body_offset = 0;
    std::vector<std::uint8_t> body;
    std::size_t body_have = 0;

    Impl(Handler& handler_ref, Options options_value) : handler(handler_ref), options(options_value) {}

    bool set_error(ErrorCode code, std::uint64_t offset, std::string message) {
        failed = true;
        if (!error) error = ParseError{code, offset, error_category(code), std::move(message)};
        return false;
    }

    void reset_header() {
        stage = Stage::Header;
        header_have = 0;
        header.fill(0);
        header_offset = 0;
        body_length = 0;
        body_offset = 0;
        body_have = 0;
        body.clear();
    }

    void start_body() {
        body_length = load_u16(header.data(), endian);
        body_offset = header_offset + 4;
        body.resize(body_length);
        body_have = 0;
        stage = Stage::Body;
    }

    bool bootstrap(std::uint8_t cpu, std::uint64_t cpu_offset) {
        if (header[2] != 0) return set_error(ErrorCode::InvalidFirstRecord, header_offset + 2,
                                             "first STDF record must be FAR with REC_TYP=0");
        if (header[3] != 10) return set_error(ErrorCode::InvalidFirstRecord, header_offset + 3,
                                              "first STDF record must be FAR with REC_SUB=10");
        switch (cpu) {
            case 0: case 2: endian = Endian::Little; break;
            case 1: endian = Endian::Big; break;
            default: return set_error(ErrorCode::UnknownByteOrder, cpu_offset,
                                      "unsupported FAR CPU_TYPE; only 0, 1 and 2 are accepted");
        }
        endian_known = true;
        start_body();
        return true;
    }

    bool process_span(const std::uint8_t* body_pointer, std::size_t body_size,
                      std::uint64_t header_offset, std::uint8_t type, std::uint8_t subtype,
                      std::uint16_t length) {
        RecordView record;
        record.header.offset = header_offset;
        record.header.body_offset = header_offset + 4;
        record.header.end_offset = header_offset + 4 + length;
        record.header.length = length;
        record.header.type = type;
        record.header.subtype = subtype;
        record.name = record_name(type, subtype);
        record.endian = endian;

        Decoder decoder(body_pointer, body_size, record, handler, error, options);
        if (!decoder.decode()) {
            failed = true;
            return false;
        }
        handler.on_record(record);
        ++records_emitted_count;
        return true;
    }

    bool process_record() {
        return process_span(body.data(), body.size(), header_offset,
                           header[2], header[3], body_length);
    }

    bool process_direct_record(const std::uint8_t* header_pointer, std::uint16_t length,
                               std::uint64_t header_offset) {
        return process_span(header_pointer + 4, length, header_offset,
                           header_pointer[2], header_pointer[3], length);
    }

    FeedStatus feed(const void* data, std::size_t size) {
        if (failed) return FeedStatus::Error;
        if (finished) {
            set_error(ErrorCode::ParserState, bytes_accepted_count,
                      "feed() called after finish()");
            return FeedStatus::Error;
        }
        if (size == 0 || data == nullptr) return FeedStatus::Ok;

        const std::uint8_t* pointer = static_cast<const std::uint8_t*>(data);
        std::size_t remaining = size;
        std::uint64_t at = bytes_accepted_count;
        bytes_accepted_count += size;

        while (remaining > 0 && !failed) {
            if (stage == Stage::Header) {
                if (header_have == 0 && endian_known) {
                    while (remaining >= 4) {
                        const std::uint64_t header_absolute = at;
                        const std::uint16_t candidate_length = load_u16(pointer, endian);
                        const std::size_t record_total = 4u + candidate_length;
                        if (remaining < record_total) break;
                        if (!process_direct_record(pointer, candidate_length, header_absolute)) {
                            return FeedStatus::Error;
                        }
                        pointer += record_total;
                        remaining -= record_total;
                        at += record_total;
                    }
                    if (remaining == 0) return FeedStatus::Ok;
                }
                if (header_have == 0) header_offset = at;
                const std::size_t need = 4 - header_have;
                const std::size_t take = std::min(remaining, need);
                std::memcpy(header.data() + header_have, pointer, take);
                header_have += take;
                pointer += take;
                remaining -= take;
                at += take;
                if (header_have < 4) break;
                if (!endian_known) stage = Stage::FirstBootstrap;
                else start_body();
                continue;
            }
            if (stage == Stage::FirstBootstrap) {
                if (!bootstrap(pointer[0], header_offset + 4)) return FeedStatus::Error;
                continue;
            }
            if (stage == Stage::Body) {
                if (body_have == body_length) {
                    if (!process_record()) return FeedStatus::Error;
                    reset_header();
                    continue;
                }
                const std::size_t need = body_length - body_have;
                const std::size_t take = std::min(remaining, need);
                std::memcpy(body.data() + body_have, pointer, take);
                body_have += take;
                pointer += take;
                remaining -= take;
                at += take;
                if (body_have == body_length) {
                    if (!process_record()) return FeedStatus::Error;
                    reset_header();
                }
            }
        }
        return failed ? FeedStatus::Error : FeedStatus::Ok;
    }

    FeedStatus finish() {
        if (failed) return FeedStatus::Error;
        if (finished) return FeedStatus::Ok;
        finished = true;
        if (stage == Stage::Header) {
            if (header_have == 0 && records_emitted_count > 0) return FeedStatus::Ok;
            set_error(ErrorCode::TruncatedStream, header_offset + header_have,
                      "truncated STDF record header");
            return FeedStatus::Error;
        }
        if (stage == Stage::FirstBootstrap) {
            if (header[2] != 0) {
                set_error(ErrorCode::InvalidFirstRecord, header_offset + 2,
                          "first STDF record must be FAR with REC_TYP=0");
                return FeedStatus::Error;
            }
            if (header[3] != 10) {
                set_error(ErrorCode::InvalidFirstRecord, header_offset + 3,
                          "first STDF record must be FAR with REC_SUB=10");
                return FeedStatus::Error;
            }
            set_error(ErrorCode::TruncatedStream, header_offset + 4,
                      "truncated FAR record: missing CPU_TYPE");
            return FeedStatus::Error;
        }
        if (stage == Stage::Body && body_have < body_length) {
            set_error(ErrorCode::TruncatedStream, body_offset + body_have,
                      "truncated STDF record body");
            return FeedStatus::Error;
        }
        return FeedStatus::Ok;
    }
};

Parser::Parser(Handler& handler, Options options) : impl_(std::make_unique<Impl>(handler, options)) {}
Parser::~Parser() = default;
FeedStatus Parser::feed(const void* data, std::size_t size) { return impl_->feed(data, size); }
FeedStatus Parser::finish() { return impl_->finish(); }
const ParseError& Parser::error() const noexcept { return impl_->error; }
bool Parser::has_error() const noexcept { return impl_->failed; }
std::uint64_t Parser::bytes_accepted() const noexcept { return impl_->bytes_accepted_count; }
std::uint64_t Parser::records_emitted() const noexcept { return impl_->records_emitted_count; }
Endian Parser::endian() const noexcept { return impl_->endian; }
bool Parser::endian_known() const noexcept { return impl_->endian_known; }
std::size_t Parser::buffered_bytes() const noexcept { return impl_->header_have + impl_->body_have; }

}  // namespace stdf4::fast
