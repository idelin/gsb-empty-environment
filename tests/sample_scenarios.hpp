// Concrete image scenarios: one clean Rock Ridge image and a family of
// malformed attack samples, all built byte-by-byte with image_builder.hpp.

#pragma once

#include "image_builder.hpp"

#include <string>
#include <vector>

namespace iso9660test {

inline std::vector<std::uint8_t> fid_bytes(const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

// Clean, well-formed ISO 9660 + Rock Ridge image: PVD+SVD+terminator,
// Type-L/M path tables, nested directory, safe NM/SL, and an acyclic in-bounds
// CE chain carrying an NM entry. Must produce zero findings.
inline std::vector<std::uint8_t> make_normal_image() {
    ImageBuilder builder(128);

    const std::vector<std::uint8_t> inside_data = fid_bytes("hello inside\n");
    builder.write_raw(60, 0, inside_data.data(), inside_data.size());
    const std::vector<std::uint8_t> root_file_data(20, 'r');
    builder.put_bytes(62, 0, root_file_data);
    const std::vector<std::uint8_t> long_file_data(100, 'A');
    builder.put_bytes(64, 0, long_file_data);

    // CE chain: root record CE1 -> sector 50 window (NM + CE2) -> sector 51 (ST).
    const std::vector<std::uint8_t> window_two = susp_entry("ST", {});
    builder.put_bytes(51, 0, window_two);
    const std::vector<std::uint8_t> ce_two = susp_ce(51, 0, static_cast<std::uint32_t>(window_two.size()));
    const std::vector<std::uint8_t> continued_nm = susp_nm_str("ce-long-name.txt");
    std::vector<std::uint8_t> window_one;
    window_one.insert(window_one.end(), continued_nm.begin(), continued_nm.end());
    window_one.insert(window_one.end(), ce_two.begin(), ce_two.end());
    builder.put_bytes(50, 0, window_one);
    const std::vector<std::uint8_t> ce_one =
        susp_ce(50, 0, static_cast<std::uint32_t>(window_one.size()));

    const std::vector<std::uint8_t> safe_sl = susp_sl({sl_text("manual.txt")});
    const std::vector<std::uint8_t> dira_nm = susp_nm_str("dir-a");
    const std::vector<std::uint8_t> sp = susp_sp();

    auto build_dira_stream = [&](std::uint32_t dira_length,
                                 std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 40;
        dot.data_length = dira_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        records.push_back(directory_record(dot));

        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));

        DirectoryRecordSpec inside;
        inside.extent = 60;
        inside.data_length = static_cast<std::uint32_t>(inside_data.size());
        inside.flags = 0;
        inside.file_id = fid_bytes("INSIDE.TXT;1");
        records.push_back(directory_record(inside));
        return concatenate_records(records);
    };
    const std::uint32_t dira_length =
        static_cast<std::uint32_t>(build_dira_stream(0, 0).size());
    const std::vector<std::uint8_t> dira_stream = build_dira_stream(dira_length, 0);
    builder.put_bytes(40, 0, dira_stream);

    auto build_root_stream = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = sp;
        records.push_back(directory_record(dot));

        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));

        DirectoryRecordSpec dira;
        dira.extent = 40;
        dira.data_length = dira_length;
        dira.flags = 0x04;
        dira.file_id = fid_bytes("DIRA");
        dira.sua = dira_nm;
        records.push_back(directory_record(dira));

        DirectoryRecordSpec file_one;
        file_one.extent = 62;
        file_one.data_length = static_cast<std::uint32_t>(root_file_data.size());
        file_one.flags = 0;
        file_one.file_id = fid_bytes("FILE.TXT;1");
        records.push_back(directory_record(file_one));

        DirectoryRecordSpec link;
        link.extent = 63;
        link.data_length = 0;
        link.flags = 0;
        link.file_id = fid_bytes("LINK.;1");
        link.sua = safe_sl;
        records.push_back(directory_record(link));

        DirectoryRecordSpec long_file;
        long_file.extent = 64;
        long_file.data_length = static_cast<std::uint32_t>(long_file_data.size());
        long_file.flags = 0;
        long_file.file_id = fid_bytes("LONG.TXT;1");
        long_file.sua = ce_one;
        records.push_back(directory_record(long_file));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root_stream(0).size());
    const std::vector<std::uint8_t> root_stream = build_root_stream(root_length);
    builder.put_bytes(32, 0, root_stream);

    const std::vector<PathTableEntrySpec> path_entries = {
        PathTableEntrySpec{{0x00}, 32, 1},
        PathTableEntrySpec{fid_bytes("DIRA"), 40, 1},
    };
    write_standard_volume(builder, 32, root_length, path_entries, true);
    return builder.take();
}

// Well-formed Rock Ridge deep relocation: root RELOC record carries CL -> 70,
// the relocated directory at 70 carries RE on its dot record and PL -> 32 on
// its dotdot record. The CL/PL pair is the canonical relocation shape and must
// NOT be reported as a cycle.
inline std::vector<std::uint8_t> make_reloc_benign_image() {
    ImageBuilder builder(128);
    const std::vector<std::uint8_t> rel_file_data = fid_bytes("REL!");
    builder.put_bytes(71, 0, rel_file_data);

    const std::vector<std::uint8_t> re_entry = susp_re();

    auto build_reloc_stream = [&](std::uint32_t reloc_length, std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 70;
        dot.data_length = reloc_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = re_entry;
        records.push_back(directory_record(dot));

        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        dotdot.sua = susp_link("PL", 32);
        records.push_back(directory_record(dotdot));

        DirectoryRecordSpec rel_file;
        rel_file.extent = 71;
        rel_file.data_length = static_cast<std::uint32_t>(rel_file_data.size());
        rel_file.flags = 0;
        rel_file.file_id = fid_bytes("RELFILE.TXT;1");
        records.push_back(directory_record(rel_file));
        return concatenate_records(records);
    };
    const std::uint32_t reloc_length =
        static_cast<std::uint32_t>(build_reloc_stream(0, 0).size());
    const std::vector<std::uint8_t> reloc_stream = build_reloc_stream(reloc_length, 0);
    builder.put_bytes(70, 0, reloc_stream);

    const std::vector<std::uint8_t> cl_entry = susp_link("CL", 70);
    const std::vector<std::uint8_t> sp = susp_sp();

    auto build_root_stream = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = sp;
        records.push_back(directory_record(dot));

        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));

        DirectoryRecordSpec reloc;
        reloc.extent = 70;
        reloc.data_length = reloc_length;
        reloc.flags = 0x04;
        reloc.file_id = fid_bytes("RELOC");
        reloc.sua = cl_entry;
        records.push_back(directory_record(reloc));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root_stream(0).size());
    const std::vector<std::uint8_t> root_stream = build_root_stream(root_length);
    builder.put_bytes(32, 0, root_stream);

    const std::vector<PathTableEntrySpec> path_entries = {
        PathTableEntrySpec{{0x00}, 32, 1},
        PathTableEntrySpec{fid_bytes("RELOC"), 70, 1},
    };
    write_standard_volume(builder, 32, root_length, path_entries, false);
    return builder.take();
}

// CE chain A -> B -> A using identical continuation window keys.
inline std::vector<std::uint8_t> make_ce_cycle_image() {
    ImageBuilder builder(128);

    const std::vector<std::uint8_t> st_entry = susp_entry("ST", {});
    // Window B at LBA 101 contains CE3 pointing back at window A (LBA 100, 32 bytes).
    const std::vector<std::uint8_t> ce_three = susp_ce(100, 0, 32);
    builder.put_bytes(101, 0, ce_three);
    // Window A at LBA 100: CE2 -> window B (28 bytes) followed by ST (4 bytes).
    const std::vector<std::uint8_t> ce_two =
        susp_ce(101, 0, static_cast<std::uint32_t>(ce_three.size()));
    std::vector<std::uint8_t> window_a;
    window_a.insert(window_a.end(), ce_two.begin(), ce_two.end());
    window_a.insert(window_a.end(), st_entry.begin(), st_entry.end());
    builder.put_bytes(100, 0, window_a);
    const std::vector<std::uint8_t> ce_one =
        susp_ce(100, 0, static_cast<std::uint32_t>(window_a.size()));

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        DirectoryRecordSpec ce_file;
        ce_file.extent = 65;
        ce_file.data_length = 8;
        ce_file.flags = 0;
        ce_file.file_id = fid_bytes("CE.TXT;1");
        ce_file.sua = ce_one;
        records.push_back(directory_record(ce_file));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// CE window starting near the end of a 64-sector image and running past EOF,
// with a non-zero in-sector offset (cross-sector style access).
inline std::vector<std::uint8_t> make_ce_oob_image() {
    ImageBuilder builder(64);
    const std::vector<std::uint8_t> bad_ce = susp_ce(63, 1024, 4096);

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec ce_file;
        ce_file.extent = 60;
        ce_file.data_length = 16;
        ce_file.flags = 0;
        ce_file.file_id = fid_bytes("CEOOB.TXT;1");
        ce_file.sua = bad_ce;
        records.push_back(directory_record(ce_file));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// CL entries form a cycle between directory streams at LBA 40 and 50.
inline std::vector<std::uint8_t> make_cl_loop_image() {
    ImageBuilder builder(128);

    auto build_stream_50 = [&](std::uint32_t len50, std::uint32_t len40) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 50;
        dot.data_length = len50;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 40;
        dotdot.data_length = len40;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        DirectoryRecordSpec back;
        back.extent = 40;
        back.data_length = len40;
        back.flags = 0x04;
        back.file_id = fid_bytes("LOOPA2");
        back.sua = susp_link("CL", 40);
        records.push_back(directory_record(back));
        return concatenate_records(records);
    };
    const std::uint32_t len50 = static_cast<std::uint32_t>(build_stream_50(0, 0).size());

    auto build_stream_40 = [&](std::uint32_t len40, std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 40;
        dot.data_length = len40;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        DirectoryRecordSpec loop_b;
        loop_b.extent = 50;
        loop_b.data_length = len50;
        loop_b.flags = 0x04;
        loop_b.file_id = fid_bytes("LOOPB");
        loop_b.sua = susp_link("CL", 50);
        records.push_back(directory_record(loop_b));
        return concatenate_records(records);
    };
    const std::uint32_t len40 = static_cast<std::uint32_t>(build_stream_40(0, 0).size());
    builder.put_bytes(50, 0, build_stream_50(len50, len40));
    builder.put_bytes(40, 0, build_stream_40(len40, 0));

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        DirectoryRecordSpec loop_a;
        loop_a.extent = 40;
        loop_a.data_length = len40;
        loop_a.flags = 0x04;
        loop_a.file_id = fid_bytes("LOOPA");
        loop_a.sua = susp_link("CL", 40);
        records.push_back(directory_record(loop_a));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(40, 0, build_stream_40(len40, root_length));
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// Mutual PL pointers on the ".." records of two sibling directories form a
// relocation-pointer cycle without any canonical CL/RE relocation shape.
inline std::vector<std::uint8_t> make_pl_loop_image() {
    ImageBuilder builder(128);

    auto build_stream_40 = [&](std::uint32_t len40, std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 40;
        dot.data_length = len40;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        dotdot.sua = susp_link("PL", 50);
        records.push_back(directory_record(dotdot));
        return concatenate_records(records);
    };
    auto build_stream_50 = [&](std::uint32_t len50, std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 50;
        dot.data_length = len50;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 32;
        dotdot.data_length = root_length;
        dotdot.flags = 0x04;
        dotdot.file_id = {0x01};
        dotdot.sua = susp_link("PL", 40);
        records.push_back(directory_record(dotdot));
        return concatenate_records(records);
    };
    const std::uint32_t len40 = static_cast<std::uint32_t>(build_stream_40(0, 0).size());
    const std::uint32_t len50 = static_cast<std::uint32_t>(build_stream_50(0, 0).size());
    builder.put_bytes(40, 0, build_stream_40(len40, 0));
    builder.put_bytes(50, 0, build_stream_50(len50, 0));

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdir;
        dotdir.extent = 40;
        dotdir.data_length = len40;
        dotdir.flags = 0x04;
        dotdir.file_id = fid_bytes("DIR40");
        records.push_back(directory_record(dotdir));
        DirectoryRecordSpec dotdir2;
        dotdir2.extent = 50;
        dotdir2.data_length = len50;
        dotdir2.flags = 0x04;
        dotdir2.file_id = fid_bytes("DIR50");
        records.push_back(directory_record(dotdir2));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// File and directory sector intervals overlap / alias.
inline std::vector<std::uint8_t> make_overlap_image() {
    ImageBuilder builder(128);

    // Directory OVDIR claims sectors [100,102); a file at LBA 101 claims [101,102).
    DirectoryRecordSpec ovdir_dot;
    ovdir_dot.extent = 100;
    ovdir_dot.data_length = 4096;
    ovdir_dot.flags = 0x04;
    ovdir_dot.file_id = {0x00};
    builder.put_bytes(100, 0, directory_record(ovdir_dot));

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec ovdir;
        ovdir.extent = 100;
        ovdir.data_length = 4096;
        ovdir.flags = 0x04;
        ovdir.file_id = fid_bytes("OVDIR");
        records.push_back(directory_record(ovdir));
        DirectoryRecordSpec ovfile;
        ovfile.extent = 101;
        ovfile.data_length = 2048;
        ovfile.flags = 0;
        ovfile.file_id = fid_bytes("OVF.TXT;1");
        records.push_back(directory_record(ovfile));
        DirectoryRecordSpec dir_two;
        dir_two.extent = 110;
        dir_two.data_length = 2048;
        dir_two.flags = 0x04;
        dir_two.file_id = fid_bytes("D2");
        records.push_back(directory_record(dir_two));
        DirectoryRecordSpec file_two;
        file_two.extent = 110;
        file_two.data_length = 100;
        file_two.flags = 0;
        file_two.file_id = fid_bytes("F2.TXT;1");
        records.push_back(directory_record(file_two));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// NM entries carrying an embedded NUL and a parent/path traversal name.
inline std::vector<std::uint8_t> make_nm_attacks_image() {
    ImageBuilder builder(128);
    const std::vector<std::uint8_t> nul_name = {'e', 'v', 'i', 'l', 0x00, '.', 't', 'x', 't'};
    const std::vector<std::uint8_t> nul_nm = susp_nm(nul_name);
    const std::vector<std::uint8_t> escape_nm = susp_nm_str("../escape");

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32;
        dot.data_length = root_length;
        dot.flags = 0x04;
        dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec nul_file;
        nul_file.extent = 66;
        nul_file.data_length = 9;
        nul_file.flags = 0;
        nul_file.file_id = fid_bytes("NUL.TXT;1");
        nul_file.sua = nul_nm;
        records.push_back(directory_record(nul_file));
        DirectoryRecordSpec escape_file;
        escape_file.extent = 67;
        escape_file.data_length = 9;
        escape_file.flags = 0;
        escape_file.file_id = fid_bytes("ESC.TXT;1");
        escape_file.sua = escape_nm;
        records.push_back(directory_record(escape_file));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// Deep directory /deep/a/b containing a symlink with five PARENT components
// plus an etc/passwd text component; resolution escapes the image root.
inline std::vector<std::uint8_t> make_sl_escape_image() {
    ImageBuilder builder(128);

    const std::vector<std::uint8_t> evil_sl = susp_sl({
        sl_special(0x04), sl_special(0x04), sl_special(0x04),
        sl_special(0x04), sl_special(0x04), sl_text("etc/passwd"),
    });

    auto build_stream_82 = [&](std::uint32_t len82, std::uint32_t len81) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 82; dot.data_length = len82; dot.flags = 0x04; dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 81; dotdot.data_length = len81; dotdot.flags = 0x04; dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        DirectoryRecordSpec link;
        link.extent = 83; link.data_length = 0; link.flags = 0;
        link.file_id = fid_bytes("EVIL.;1"); link.sua = evil_sl;
        records.push_back(directory_record(link));
        return concatenate_records(records);
    };
    const std::uint32_t len82 = static_cast<std::uint32_t>(build_stream_82(0, 0).size());

    auto build_stream_81 = [&](std::uint32_t len81, std::uint32_t len80) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 81; dot.data_length = len81; dot.flags = 0x04; dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 80; dotdot.data_length = len80; dotdot.flags = 0x04; dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        DirectoryRecordSpec bdir;
        bdir.extent = 82; bdir.data_length = len82; bdir.flags = 0x04; bdir.file_id = fid_bytes("B");
        records.push_back(directory_record(bdir));
        return concatenate_records(records);
    };
    const std::uint32_t len81 = static_cast<std::uint32_t>(build_stream_81(0, 0).size());

    auto build_stream_80 = [&](std::uint32_t len80, std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 80; dot.data_length = len80; dot.flags = 0x04; dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 32; dotdot.data_length = root_length; dotdot.flags = 0x04; dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        DirectoryRecordSpec adir;
        adir.extent = 81; adir.data_length = len81; adir.flags = 0x04; adir.file_id = fid_bytes("A");
        records.push_back(directory_record(adir));
        return concatenate_records(records);
    };
    const std::uint32_t len80 = static_cast<std::uint32_t>(build_stream_80(0, 0).size());
    builder.put_bytes(82, 0, build_stream_82(len82, len81));
    builder.put_bytes(81, 0, build_stream_81(len81, len80));
    builder.put_bytes(80, 0, build_stream_80(len80, 0));

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32; dot.data_length = root_length; dot.flags = 0x04; dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec deep;
        deep.extent = 80; deep.data_length = len80; deep.flags = 0x04; deep.file_id = fid_bytes("DEEP");
        records.push_back(directory_record(deep));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(80, 0, build_stream_80(len80, root_length));
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// SL target with an embedded NUL in a component text.
inline std::vector<std::uint8_t> make_sl_nul_image() {
    ImageBuilder builder(128);
    const std::vector<std::uint8_t> nul_target = {'a', 'b', 'c', 0x00, 'd', 'e', 'f'};
    const std::vector<std::uint8_t> sl = susp_sl({SlComponentSpec{0, nul_target}});

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32; dot.data_length = root_length; dot.flags = 0x04; dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec link;
        link.extent = 84; link.data_length = 0; link.flags = 0;
        link.file_id = fid_bytes("NULSL.;1"); link.sua = sl;
        records.push_back(directory_record(link));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// SL component length claims more bytes than the SL record contains.
inline std::vector<std::uint8_t> make_sl_component_oob_image() {
    ImageBuilder builder(128);
    const std::vector<std::uint8_t> bad_sl = susp_sl_truncated_component();

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32; dot.data_length = root_length; dot.flags = 0x04; dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec link;
        link.extent = 85; link.data_length = 0; link.flags = 0;
        link.file_id = fid_bytes("BADSL.;1"); link.sua = bad_sl;
        records.push_back(directory_record(link));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

// Multiple dual-endian fields carry disagreeing LE/BE copies: PVD volume space,
// a directory record extent, a CL location and a CE block location.
inline std::vector<std::uint8_t> make_endian_disguise_image() {
    ImageBuilder builder(128);

    const std::vector<std::uint8_t> st = susp_entry("ST", {});
    builder.put_bytes(100, 0, st);
    const std::uint32_t st_size = static_cast<std::uint32_t>(st.size());
    const std::vector<std::uint8_t> mismatch_ce =
        susp_ce(100, 0, st_size, true, 101, 0, st_size);
    const std::vector<std::uint8_t> mismatch_cl = susp_link("CL", 40, true, 41);

    auto build_stream_40 = [&](std::uint32_t len40, std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 40; dot.data_length = len40; dot.flags = 0x04; dot.file_id = {0x00};
        records.push_back(directory_record(dot));
        DirectoryRecordSpec dotdot;
        dotdot.extent = 32; dotdot.data_length = root_length; dotdot.flags = 0x04; dotdot.file_id = {0x01};
        records.push_back(directory_record(dotdot));
        return concatenate_records(records);
    };
    const std::uint32_t len40 = static_cast<std::uint32_t>(build_stream_40(0, 0).size());
    builder.put_bytes(40, 0, build_stream_40(len40, 0));

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32; dot.data_length = root_length; dot.flags = 0x04; dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec cld;
        cld.extent = 40; cld.extent_mismatch = true; cld.extent_be_override = 41;
        cld.data_length = len40; cld.flags = 0x04; cld.file_id = fid_bytes("CLD");
        cld.sua = mismatch_cl;
        records.push_back(directory_record(cld));
        DirectoryRecordSpec ce_file;
        ce_file.extent = 68; ce_file.data_length = 4; ce_file.flags = 0;
        ce_file.file_id = fid_bytes("ENDIAN.TXT;1"); ce_file.sua = mismatch_ce;
        records.push_back(directory_record(ce_file));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);

    // Corrupt the BE copy of PVD volume_space_size (PVD at LBA 16, field at +80).
    const std::size_t be_volume_space = static_cast<std::size_t>(16) * kSectorSize + 84;
    builder.image[be_volume_space] ^= 0xff;
    return builder.take();
}

// Extreme 32-bit LBA/length values force u32 wrap and range-out-of-bounds.
inline std::vector<std::uint8_t> make_integer_overflow_image() {
    ImageBuilder builder(128);

    auto build_root = [&](std::uint32_t root_length) {
        std::vector<std::vector<std::uint8_t>> records;
        DirectoryRecordSpec dot;
        dot.extent = 32; dot.data_length = root_length; dot.flags = 0x04; dot.file_id = {0x00};
        dot.sua = susp_sp();
        records.push_back(directory_record(dot));
        DirectoryRecordSpec big;
        big.extent = 0xFFFFFF00u;
        big.data_length = 0xFFFFFFFFu;
        big.flags = 0;
        big.file_id = fid_bytes("BIG.TXT;1");
        records.push_back(directory_record(big));
        return concatenate_records(records);
    };
    const std::uint32_t root_length = static_cast<std::uint32_t>(build_root(0).size());
    builder.put_bytes(32, 0, build_root(root_length));

    write_standard_volume(builder, 32, root_length,
                          {PathTableEntrySpec{{0x00}, 32, 1}}, false);
    return builder.take();
}

}  // namespace iso9660test
