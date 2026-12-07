// Generates small OMF-386 fixture files (one clean module and several malicious
// payloads) into a target directory. Used to populate samples/ and to provide
// reproducible end-to-end inputs for omfscan. The generator reuses the same
// spec-faithful builder as the unit tests.
#include "omf_builder.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace omftest;

namespace {

void write_file(const std::string& path, const std::vector<std::uint8_t>& data) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
}

void emit_common_tables(OmfImage& image) {
    image.theadr("demo");
    image.lnames({"_TEXT", "CODE", "DGROUP", "_DATA", "DATA"});
    image.segdef16(0x68, 64, 1, 2);
    image.segdef16(0x68, 32, 4, 5);
    image.grpdef(3, {2});
    image.extdef({"_printf"});
}

std::vector<std::uint8_t> fill_bytes(std::uint8_t value, std::size_t count) {
    return std::vector<std::uint8_t>(count, value);
}

}  // namespace

int main(int argc, char** argv) {
    std::string dir = (argc > 1) ? argv[1] : "samples";

    {
        OmfImage image;
        emit_common_tables(image);
        image.pubdef(0, 1, 0, {{"_main", 0, 0}});
        image.ledata(0xA0, 1, 0, fill_bytes(0x90, 16));
        Writer fixupp;
        fixupp.raw(OmfImage::thread_subrecord(false, 2, 0, 1).bytes);
        Writer explicit_a;
        explicit_a.index(1);
        explicit_a.index(1);
        explicit_a.u16(0);
        fixupp.raw(OmfImage::fixup_subrecord(0, 1, 0x00, explicit_a).bytes);
        fixupp.raw(OmfImage::fixup_subrecord(4, 1, 0x83, Writer{}).bytes);
        image.fixupp(fixupp);
        image.modend();
        write_file(dir + "/valid_module.omf", image.data());
    }

    {
        OmfImage image;
        emit_common_tables(image);
        image.ledata(0xA0, 1, 0, fill_bytes(0x90, 16));
        image.modend();
        std::vector<std::uint8_t> broken = image.data();
        broken[6] = static_cast<std::uint8_t>(broken[6] ^ 0x01);
        write_file(dir + "/mal_checksum.omf", broken);
    }

    {
        OmfImage image;
        emit_common_tables(image);
        image.lidata(0xA2, 1, 0, OmfImage::lidata_chain(5, 65535));
        image.modend();
        write_file(dir + "/mal_lidata_bomb.omf", image.data());
    }

    {
        OmfImage image;
        image.theadr("bad");
        image.lnames({"_TEXT", "CODE"});
        image.segdef16(0x68, 16, 1, 2);
        image.ledata(0xA0, 1, 8, fill_bytes(0xCC, 32));
        image.modend();
        write_file(dir + "/mal_segment_oob.omf", image.data());
    }

    {
        OmfImage image;
        emit_common_tables(image);
        image.ledata(0xA0, 1, 0, fill_bytes(0x90, 16));
        Writer fixupp;
        fixupp.raw(OmfImage::fixup_subrecord(4, 1, 0x83, Writer{}).bytes);
        image.fixupp(fixupp);
        image.modend();
        write_file(dir + "/mal_thread.omf", image.data());
    }

    {
        OmfImage image;
        emit_common_tables(image);
        image.ledata(0xA0, 1, 0, fill_bytes(0x90, 16));
        Writer fixupp;
        fixupp.raw(OmfImage::thread_subrecord(false, 3, 0).bytes);
        fixupp.raw(OmfImage::fixup_subrecord(0, 1, 0x83, Writer{}).bytes);
        fixupp.raw(OmfImage::fixup_subrecord(1, 1, 0x83, Writer{}).bytes);
        image.fixupp(fixupp);
        image.modend();
        write_file(dir + "/mal_patch_overlap.omf", image.data());
    }

    {
        OmfImage image;
        emit_common_tables(image);
        Writer fixupp;
        fixupp.raw(OmfImage::thread_subrecord(false, 3, 0).bytes);
        fixupp.raw(OmfImage::fixup_subrecord(0, 1, 0x83, Writer{}).bytes);
        image.fixupp(fixupp);
        image.modend();
        write_file(dir + "/mal_orphan.omf", image.data());
    }

    std::cout << "wrote 7 OMF fixtures to " << dir << '\n';
    return 0;
}
