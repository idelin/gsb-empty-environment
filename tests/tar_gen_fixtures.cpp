// Generates deterministic valid and malformed fixture archives for the CLI/CTest
// smoke tests and for external cross-checks against system tar/bsdtar.

#include "tar_test_util.hpp"

#include <filesystem>
#include <iostream>

using namespace tarstream;
using namespace tsu;

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    std::string directory = argc > 1 ? argv[1] : ".";
    std::error_code ec;
    fs::create_directories(directory, ec);

    auto write = [&](const std::string& name, const TarWriter& writer) {
        std::string path = directory + "/" + name;
        writer.writeToFile(path);
        std::cout << "fixture " << path << " (" << writer.size() << " bytes)\n";
    };

    // Rich valid PAX archive: global table, local path/size override, links,
    // directory and a GNU long name.
    {
        TarWriter writer;
        writer.addPax({{"uname", "globuser"},
                       {"gname", "globgroup"},
                       {"comment", "global-attribute"}},
                      true, "PaxHeaders/global");

        const std::string long_path =
            "pax/" + std::string(120, 'x') + "/this-path-is-longer-than-the-ustar-field.txt";
        const std::string content_a = "PAX override payload\n";
        writer.addPax({{"path", long_path},
                       {"size", std::to_string(content_a.size())},
                       {"mtime", "1700000000.5"}});
        HeaderSpec a;
        a.name = "placeholder-a";
        a.size = 0;
        writer.addHeader(a);
        writer.addPayload(content_a);

        HeaderSpec dir;
        dir.name = "adir/";
        dir.typeflag = '5';
        dir.mode = 0755;
        writer.addHeader(dir);

        HeaderSpec link;
        link.name = "adir/link";
        link.typeflag = '2';
        link.linkname = "../placeholder-a";
        writer.addHeader(link);

        writer.addGnuLong("gnu/" + std::string(150, 'z') + "/long-name.bin", 'L');
        HeaderSpec gnu_file;
        gnu_file.name = "gnu-short";
        gnu_file.size = 5;
        writer.addHeader(gnu_file);
        writer.addPayload("hello");
        writer.addZeroBlocks(2);
        write("pax_basic.tar", writer);
    }

    // Valid GNU.sparse.map PAX sparse archive (matches the libarchive probe).
    {
        TarWriter writer;
        writer.addPax({{"GNU.sparse.map", "0,10,1024,20"}});
        HeaderSpec sparse;
        sparse.name = "sparse.dat";
        sparse.typeflag = 'S';
        sparse.size = 30;
        writer.addHeader(sparse);
        writer.addPayload(std::string(10, 'A') + std::string(20, 'B'));
        writer.addZeroBlocks(2);
        write("sparse_map.tar", writer);
    }

    // Sparse map with explicit real size and a regular typeflag.
    {
        TarWriter writer;
        writer.addPax({{"GNU.sparse.map", "0,16,512,32"},
                       {"GNU.sparse.realsize", "2048"}});
        HeaderSpec sparse;
        sparse.name = "sparse2.dat";
        sparse.typeflag = '0';
        sparse.size = 48;
        writer.addHeader(sparse);
        writer.addPayload(std::string(16, 'C') + std::string(32, 'D'));
        writer.addZeroBlocks(2);
        write("sparse_realsize.tar", writer);
    }

    // Plain ustar archive for oracle cross-checks.
    {
        TarWriter writer;
        HeaderSpec f;
        f.name = "plain/hello.txt";
        f.mode = 0644;
        f.uid = 1000;
        f.gid = 1000;
        f.uname = "delin";
        f.gname = "staff";
        f.mtime = 1700000000;
        const std::string content = "plain ustar content\n";
        f.size = content.size();
        writer.addHeader(f);
        writer.addPayload(content);
        HeaderSpec sym;
        sym.name = "plain/sym";
        sym.typeflag = '2';
        sym.linkname = "hello.txt";
        writer.addHeader(sym);
        writer.addZeroBlocks(2);
        write("ustar_basic.tar", writer);
    }

    // Path-traversal symlink fixture for CLI security checks.
    {
        TarWriter writer;
        HeaderSpec evil;
        evil.name = "evil/link";
        evil.typeflag = '2';
        evil.linkname = "../../../../tmp/should-not-escape";
        writer.addHeader(evil);
        writer.addZeroBlocks(2);
        write("traversal_symlink.tar", writer);
    }

    // --- Malformed fixtures (must fail with the documented error kinds) ----
    {
        TarWriter writer;
        HeaderSpec bad;
        bad.name = "bad-checksum.txt";
        bad.size = 4;
        bad.corrupt_checksum = true;
        writer.addHeader(bad);
        writer.addPayload("data");
        writer.addZeroBlocks(2);
        write("bad_checksum.tar", writer);
    }
    {
        TarWriter writer;
        writer.addPaxRaw("not-a-valid-pax-record\n");
        writer.addZeroBlocks(2);
        write("pax_syntax.tar", writer);
    }
    {
        TarWriter writer;
        writer.addPax({{"GNU.sparse.map", "0,100,50,10"}});
        HeaderSpec sparse;
        sparse.name = "overlap.dat";
        sparse.typeflag = 'S';
        sparse.size = 110;
        writer.addHeader(sparse);
        writer.addPayload(std::string(110, 'X'));
        writer.addZeroBlocks(2);
        write("sparse_overlap.tar", writer);
    }
    {
        TarWriter writer;
        HeaderSpec f;
        f.name = "truncated-eof.txt";
        f.size = 3;
        writer.addHeader(f);
        writer.addPayload("abc");
        writer.addZeroBlocks(1);  // only one zero block: abnormal truncation
        write("single_zero_block.tar", writer);
    }
    {
        TarWriter writer;
        writer.addPax({{"GNU.sparse.map", "-1,10"}});
        HeaderSpec sparse;
        sparse.name = "negative.dat";
        sparse.typeflag = 'S';
        sparse.size = 10;
        writer.addHeader(sparse);
        writer.addPayload(std::string(10, 'Y'));
        writer.addZeroBlocks(2);
        write("sparse_negative.tar", writer);
    }

    return 0;
}
