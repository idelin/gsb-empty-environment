// Generates a set of valid and adversarial CramFS images used by CTest CLI
// integration checks and for manual experimentation with cramfs_guard_cli.

#include "image_builder.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace cramfs_test;

namespace {

void writeFixture(const std::string& directory, const std::string& name,
                  const std::vector<std::uint8_t>& bytes) {
    const std::string path = directory + "/" + name;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        throw std::runtime_error("cannot write fixture: " + path);
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    std::cout << "wrote " << path << " (" << bytes.size() << " bytes)\n";
}

std::vector<std::uint8_t> parentCycleFixture() {
    BuiltImage image = buildDefaultImage();
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/evil"),
        cramfs_guard::kSuperRecordSize >> cramfs_guard::kOffsetUnitShift);
    return image.bytes;
}

std::vector<std::uint8_t> siblingRingFixture() {
    BuiltImage image = ImageBuilder().setTree(makeRingTree()).build();
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/ringA/ringC"),
        static_cast<std::uint32_t>(image.dataOffset.at("/ringB") >>
                                   cramfs_guard::kOffsetUnitShift));
    ImageBuilder::setInodeOffsetUnits(
        image.bytes, image.inodeOffset.at("/ringB/ringD"),
        static_cast<std::uint32_t>(image.dataOffset.at("/ringA") >>
                                   cramfs_guard::kOffsetUnitShift));
    return image.bytes;
}

std::vector<std::uint8_t> blockOverlapFixture() {
    RawCramfs raw(512);
    raw.inode(cramfs_guard::kRootInodeOffset, 0x41ED, 32, 0, 13);
    raw.inode(52, 0x81A4, 4096, 1, 200 >> 2);
    raw.writeName(64, "a");
    raw.inode(68, 0x81A4, 8192, 1, 120 >> 2);
    raw.writeName(80, "b");
    raw.u32(200, 260);
    raw.u32(120, 160);
    raw.u32(124, 260);
    raw.sealSuper(512);
    return raw.bytes();
}

}  // namespace

int main(int argc, char** argv) {
    try {
        const std::string directory = argc > 1 ? argv[1] : "fixtures";
        fs::create_directories(directory);

        BuiltImage valid = buildDefaultImage();
        writeFixture(directory, "valid.cramfs", valid.bytes);

        std::vector<std::uint8_t> badMagic = valid.bytes;
        badMagic[0] ^= 0xFF;
        writeFixture(directory, "bad_magic.cramfs", badMagic);

        std::vector<std::uint8_t> crcBad = valid.bytes;
        ImageBuilder::patchByte(crcBad, 12, 0x01);
        writeFixture(directory, "crc_bad.cramfs", crcBad);

        writeFixture(directory, "parent_cycle.cramfs", parentCycleFixture());
        writeFixture(directory, "sibling_ring.cramfs", siblingRingFixture());

        BuiltImage escape =
            ImageBuilder().setTree(makeEscapeTree("../../../../etc/passwd"))
                .build();
        writeFixture(directory, "symlink_escape.cramfs", escape.bytes);

        BuiltImage oob = buildDefaultImage();
        ImageBuilder::setInodeOffsetUnits(
            oob.bytes, oob.inodeOffset.at("/etc"), 0x3FFFFFFu);
        writeFixture(directory, "offset_oob.cramfs", oob.bytes);

        BuiltImage bptBad = buildDefaultImage();
        ImageBuilder::patchBlockPointer(
            bptBad.bytes, bptBad.bptOffset.at("/bin/ls"), 1,
            cramfs_guard::kBlockPointerMask);
        writeFixture(directory, "bpt_oob.cramfs", bptBad.bytes);

        writeFixture(directory, "block_overlap.cramfs", blockOverlapFixture());

        std::cout << "fixture generation complete\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "fixture generation failed: " << error.what() << "\n";
        return 1;
    }
}
