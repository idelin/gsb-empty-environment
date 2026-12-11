#include "nitf_builder.hpp"

#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: make_sample OUTPUT.nitf\n";
        return 2;
    }

    nitf_test::TestFile file;
    file.file_user_tres = {nitf_test::make_tre("FILEUD", "file-user-payload")};
    file.file_extended_tres = {nitf_test::make_tre("FILEX0", "file-extended-payload")};

    nitf_test::TestSegment image;
    image.kind = nitf::SegmentKind::Image;
    image.identifier = "IMG0000001";
    image.data = nitf_test::repeating_bytes(4096U, std::byte{0xA5});
    image.user_tres = {nitf_test::make_tre("UDT001", "user-image-tre")};
    image.extended_tres = {nitf_test::make_tre("IMT001", "image-tre-payload")};
    file.segments.push_back(image);

    nitf_test::TestSegment graphic;
    graphic.kind = nitf::SegmentKind::Graphic;
    graphic.identifier = "GRP0000001";
    graphic.data = std::vector<std::byte>{
        reinterpret_cast<const std::byte*>("GRAPHIC-DATA"),
        reinterpret_cast<const std::byte*>("GRAPHIC-DATA") + 12};
    graphic.extended_tres = {nitf_test::make_tre("GRP001", "graphic-tre-payload")};
    file.segments.push_back(graphic);

    nitf_test::TestSegment text;
    text.kind = nitf::SegmentKind::Text;
    text.identifier = "TXT0001";
    text.data = std::vector<std::byte>{
        reinterpret_cast<const std::byte*>("TEXT-DATA-PAYLOAD"),
        reinterpret_cast<const std::byte*>("TEXT-DATA-PAYLOAD") + 17};
    text.extended_tres = {nitf_test::make_tre("TXT001", "text-tre-payload")};
    file.segments.push_back(text);

    nitf_test::TestSegment des;
    des.kind = nitf::SegmentKind::DataExtension;
    des.identifier = "TRE_OVERFLOW";
    des.des_overflow = true;
    des.extended_tres = {nitf_test::make_tre("OVF001", "overflow-one"),
                         nitf_test::make_tre("OVF002", "overflow-two-payload")};
    file.segments.push_back(des);

    nitf_test::TestSegment reserved;
    reserved.kind = nitf::SegmentKind::ReservedExtension;
    reserved.identifier = "RESV000001";
    reserved.data = std::vector<std::byte>{
        reinterpret_cast<const std::byte*>("RES-DATA"),
        reinterpret_cast<const std::byte*>("RES-DATA") + 8};
    file.segments.push_back(reserved);

    const nitf_test::Bytes bytes = nitf_test::build_nitf(file);
    std::ofstream output(argv[1], std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "cannot open output\n";
        return 2;
    }
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    if (!output) {
        std::cerr << "write failed\n";
        return 2;
    }
    std::cout << argv[1] << ' ' << bytes.size() << " bytes\n";
    return 0;
}
