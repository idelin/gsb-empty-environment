#include "fusefs/vfs_core.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__,          \
                         __LINE__, #cond);                             \
        }                                                               \
    } while (0)

#define CHECK_ERRNO(expr, expected_errno)                               \
    do {                                                                \
        ++g_checks;                                                     \
        bool caught = false;                                            \
        try {                                                           \
            (void)(expr);                                              \
        } catch (const fusefs::FsError& e) {                           \
            caught = (e.code().value() == (expected_errno));            \
            if (!caught) {                                             \
                ++g_failures;                                           \
                std::fprintf(stderr,                                   \
                             "FAIL %s:%d: expected errno %d got %d\n",  \
                             __FILE__, __LINE__, (expected_errno),      \
                             e.code().value());                        \
            }                                                          \
        }                                                              \
        if (!caught) {                                                 \
            ++g_failures;                                               \
            std::fprintf(stderr, "FAIL %s:%d: no FsError from %s\n",    \
                         __FILE__, __LINE__, #expr);                    \
        }                                                              \
    } while (0)

struct ReclaimEvent {
    uint64_t ino;
    fusefs::FileType type;
};

void record_reclaim(uint64_t ino, fusefs::FileType type, void* user_data) {
    auto* events = static_cast<std::vector<ReclaimEvent>*>(user_data);
    events->push_back(ReclaimEvent{ino, type});
}

fusefs::VfsCore make_core(std::vector<ReclaimEvent>& events) {
    return fusefs::VfsCore(record_reclaim, &events);
}

// ---- Counter triad: create / lookup / open / release / forget -----------

void test_lifecycle_counts() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t f = fs.create_file(fusefs::ROOT_INODE, "a");
    fusefs::InodeInfo info = fs.stat(f);
    CHECK(info.nlink == 1);
    CHECK(info.lookup_cnt == 1);
    CHECK(info.open_fh_cnt == 0);
    CHECK(info.type == fusefs::FileType::Regular);

    const uint64_t looked = fs.lookup(fusefs::ROOT_INODE, "a");
    CHECK(looked == f);
    CHECK(fs.stat(f).lookup_cnt == 2);

    const uint64_t fh = fs.open(f);
    CHECK(fs.stat(f).open_fh_cnt == 1);
    fs.write(fh, "hello", false);
    fs.write(fh, " world", true);
    CHECK(fs.read(fh) == "hello world");

    // Partial forget is legal; inode must survive while references remain.
    fs.forget(f, 1);
    CHECK(fs.stat(f).lookup_cnt == 1);
    CHECK(fs.exists(f));

    fs.release(fh);
    CHECK(fs.stat(f).open_fh_cnt == 0);
    CHECK(fs.exists(f));

    fs.forget(f, 1);
    // nlink is still 1: dentry keeps the inode alive regardless of cache.
    CHECK(fs.exists(f));
    CHECK(events.empty());

    // Over-debit must be rejected and leave the counter untouched.
    fs.lookup(fusefs::ROOT_INODE, "a");  // lookup_cnt -> 1 again
    CHECK_ERRNO(fs.forget(f, 2), EINVAL);
    CHECK(fs.stat(f).lookup_cnt == 1);

    fs.forget(f, 1);
    fs.unlink(fusefs::ROOT_INODE, "a");
    CHECK(events.size() == 1U);
    CHECK(events[0].ino == f);
    CHECK(!fs.exists(f));
}

// ---- Orphan: nlink == 0 while handles / lookups linger ------------------

void test_orphan_delayed_reclaim() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t f = fs.create_file(fusefs::ROOT_INODE, "orphan");
    fs.lookup(fusefs::ROOT_INODE, "orphan");  // extra lookup: count == 2
    const uint64_t fh1 = fs.open(f);
    const uint64_t fh2 = fs.open(f);
    fs.write(fh1, "payload", false);

    fs.unlink(fusefs::ROOT_INODE, "orphan");
    CHECK(fs.exists(f));
    CHECK(events.empty());
    fusefs::InodeInfo orphan = fs.stat(f);
    CHECK(orphan.nlink == 0);
    CHECK(orphan.lookup_cnt == 2);
    CHECK(orphan.open_fh_cnt == 2);

    // Data stays fully readable/writable through the surviving handles.
    CHECK(fs.read(fh1) == "payload");
    CHECK(fs.read(fh2) == "payload");
    fs.write(fh2, "!", true);
    CHECK(fs.read(fh1) == "payload!");

    fs.release(fh1);
    CHECK(fs.exists(f));
    CHECK(events.empty());

    fs.forget(f, 1);
    CHECK(fs.exists(f));
    CHECK(events.empty());

    // One handle and one lookup still pin the inode.
    CHECK(fs.stat(f).open_fh_cnt == 1);
    CHECK(fs.stat(f).lookup_cnt == 1);

    fs.release(fh2);
    CHECK(fs.exists(f));
    fs.forget(f, 1);

    // Exact trigger point: the instant the final counter reaches zero.
    CHECK(events.size() == 1U);
    CHECK(events[0].ino == f);
    CHECK(events[0].type == fusefs::FileType::Regular);
    CHECK(!fs.exists(f));
    CHECK_ERRNO(fs.stat(f), ENOENT);
}

// ---- Reverse order: forget first, release later -------------------------

void test_orphan_reclaim_via_release() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t f = fs.create_file(fusefs::ROOT_INODE, "x");
    const uint64_t fh = fs.open(f);
    fs.unlink(fusefs::ROOT_INODE, "x");
    fs.forget(f, 1);
    CHECK(fs.exists(f));  // open handle pins it
    fs.release(fh);
    CHECK(events.size() == 1U);
    CHECK(events[0].ino == f);
    CHECK(!fs.exists(f));
    CHECK_ERRNO(fs.release(fh), EBADF);
}

// ---- BATCH_FORGET atomicity ---------------------------------------------

void test_batch_forget() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t a = fs.create_file(fusefs::ROOT_INODE, "a");
    const uint64_t b = fs.create_file(fusefs::ROOT_INODE, "b");
    fs.lookup(fusefs::ROOT_INODE, "a");  // a lookup_cnt == 2

    std::vector<fusefs::VfsCore::ForgetRequest> bad = {
        {a, 1}, {b, 99}};
    CHECK_ERRNO(fs.batch_forget(bad), EINVAL);
    // Atomic failure: the first pair must not have been applied either.
    CHECK(fs.stat(a).lookup_cnt == 2);
    CHECK(fs.stat(b).lookup_cnt == 1);

    std::vector<fusefs::VfsCore::ForgetRequest> good = {{a, 2}, {b, 1}};
    fs.batch_forget(good);
    CHECK(fs.stat(a).lookup_cnt == 0);
    CHECK(fs.stat(b).lookup_cnt == 0);
    CHECK(events.empty());  // nlink still 1 for both

    fs.unlink(fusefs::ROOT_INODE, "a");
    fs.unlink(fusefs::ROOT_INODE, "b");
    CHECK(events.size() == 2U);

    CHECK_ERRNO(fs.batch_forget({{a, 1}}), ENOENT);
}

// ---- Default rename: overwrite rules and hard-link no-op ----------------

void test_rename_default() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t f1 = fs.create_file(fusefs::ROOT_INODE, "f1");
    const uint64_t f2 = fs.create_file(fusefs::ROOT_INODE, "f2");

    // Same-inode rename (a hard link onto another name of the same inode) is
    // a POSIX no-op success.
    fs.link(fusefs::ROOT_INODE, "f1alias", f1);
    fs.rename(fusefs::ROOT_INODE, "f1", fusefs::ROOT_INODE, "f1alias");
    CHECK(fs.lookup(fusefs::ROOT_INODE, "f1alias") == f1);
    CHECK(fs.stat(f1).nlink == 2);
    fs.forget(f1, 1);  // balance the extra lookup just performed

    // File overwriting a file: victim loses its last name and is reclaimed
    // once its lookup reference is dropped.
    fs.rename(fusefs::ROOT_INODE, "f1", fusefs::ROOT_INODE, "f2");
    CHECK_ERRNO(fs.lookup(fusefs::ROOT_INODE, "f1"), ENOENT);
    CHECK(fs.lookup(fusefs::ROOT_INODE, "f2") == f1);
    fs.forget(f1, 1);
    CHECK(fs.exists(f2));          // nlink == 0 but lookup_cnt == 1
    CHECK(fs.stat(f2).nlink == 0);
    fs.forget(f2, 1);
    CHECK(!fs.exists(f2));
    CHECK(events.size() == 1U);
    CHECK(events[0].ino == f2);

    // File vs directory mutual overwrite is rejected either direction.
    const uint64_t d = fs.mkdir(fusefs::ROOT_INODE, "d");
    fs.create_file(fusefs::ROOT_INODE, "f3");
    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "f3", fusefs::ROOT_INODE, "d", 0),
        EISDIR);
    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "d", fusefs::ROOT_INODE, "f3", 0),
        ENOTDIR);

    // Non-empty directory overwrite rejected with ENOTEMPTY.
    const uint64_t d2 = fs.mkdir(fusefs::ROOT_INODE, "d2");
    const uint64_t d3 = fs.mkdir(fusefs::ROOT_INODE, "d3");
    fs.create_file(d, "inside");
    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "d2", fusefs::ROOT_INODE, "d", 0),
        ENOTEMPTY);

    // Empty directory overwrite: the victim loses all names immediately but
    // stays in the table as an orphan until its lookup reference is dropped.
    fs.forget(d2, 1);
    fs.forget(d3, 1);
    fs.rename(fusefs::ROOT_INODE, "d3", fusefs::ROOT_INODE, "d2", 0);
    CHECK(!fs.exists(d2));
    CHECK(events.size() == 2U);
    CHECK(events[1].ino == d2);
    CHECK(events[1].type == fusefs::FileType::Directory);
    CHECK(fs.lookup(fusefs::ROOT_INODE, "d2") == d3);
    fs.forget(d3, 1);
    CHECK(fs.stat(d3).nlink == 2);
    CHECK(fs.stat(fusefs::ROOT_INODE).nlink == 4);  // root + d, d3 children
}

// ---- RENAME_FLAG_NOREPLACE ----------------------------------------------------

void test_rename_noreplace() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t f1 = fs.create_file(fusefs::ROOT_INODE, "f1");
    fs.create_file(fusefs::ROOT_INODE, "f2");
    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "f1", fusefs::ROOT_INODE, "f2",
                  fusefs::RENAME_FLAG_NOREPLACE),
        EEXIST);
    // Tree untouched.
    CHECK(fs.lookup(fusefs::ROOT_INODE, "f1") == f1);
    fs.forget(f1, 1);

    // Missing target works normally under NOREPLACE.
    fs.rename(fusefs::ROOT_INODE, "f1", fusefs::ROOT_INODE, "f3",
              fusefs::RENAME_FLAG_NOREPLACE);
    CHECK(fs.lookup(fusefs::ROOT_INODE, "f3") == f1);
    fs.forget(f1, 1);
    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "f3", fusefs::ROOT_INODE, "f2",
                  fusefs::RENAME_FLAG_NOREPLACE | fusefs::RENAME_FLAG_EXCHANGE),
        EINVAL);
}

// ---- RENAME_FLAG_EXCHANGE: file/file and dir/dir swaps -----------------------

void test_rename_exchange() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t f1 = fs.create_file(fusefs::ROOT_INODE, "f1");
    const uint64_t f2 = fs.create_file(fusefs::ROOT_INODE, "f2");
    const uint64_t fh = fs.open(f1);
    fs.write(fh, "one", false);

    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "f1", fusefs::ROOT_INODE, "missing",
                  fusefs::RENAME_FLAG_EXCHANGE),
        ENOENT);

    fs.rename(fusefs::ROOT_INODE, "f1", fusefs::ROOT_INODE, "f2",
              fusefs::RENAME_FLAG_EXCHANGE);
    CHECK(fs.lookup(fusefs::ROOT_INODE, "f1") == f2);
    CHECK(fs.lookup(fusefs::ROOT_INODE, "f2") == f1);
    fs.forget(f2, 1);
    fs.forget(f1, 1);
    CHECK(fs.read(fh) == "one");  // handle still bound to f1
    CHECK(fs.stat(f1).nlink == 1);
    CHECK(fs.stat(f2).nlink == 1);
    fs.release(fh);

    // Directory exchange across two parent directories: parent pointers and
    // the parents' nlink values must be rewritten atomically.
    const uint64_t p1 = fs.mkdir(fusefs::ROOT_INODE, "p1");
    const uint64_t p2 = fs.mkdir(fusefs::ROOT_INODE, "p2");
    const uint64_t a = fs.mkdir(p1, "a");
    const uint64_t b = fs.mkdir(p2, "b");
    fs.create_file(a, "marker_a");

    const uint64_t p1_nlink_before = fs.stat(p1).nlink;
    const uint64_t p2_nlink_before = fs.stat(p2).nlink;

    fs.rename(p1, "a", p2, "b", fusefs::RENAME_FLAG_EXCHANGE);

    // EXCHANGE swaps the inodes behind the two names; the names themselves
    // stay put.
    CHECK(fs.lookup(p1, "a") == b);
    CHECK(fs.lookup(p2, "b") == a);
    CHECK(fs.stat(a).parent == p2);
    CHECK(fs.stat(b).parent == p1);
    CHECK(fs.stat(p1).nlink == p1_nlink_before);
    CHECK(fs.stat(p2).nlink == p2_nlink_before);

    // Each subtree travels with its inode and arrives intact.
    const auto p2_entries = fs.readdir(p2);
    bool found_marker = false;
    for (const auto& e : fs.readdir(a)) {
        if (e.name == "marker_a") found_marker = true;
    }
    CHECK(found_marker);
    CHECK(p2_entries.size() == 1U);

    // Swapping a file with a directory is forbidden.
    const uint64_t plain = fs.create_file(fusefs::ROOT_INODE, "plain");
    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "plain", fusefs::ROOT_INODE, "p1",
                  fusefs::RENAME_FLAG_EXCHANGE),
        EISDIR);
    CHECK_ERRNO(
        fs.rename(fusefs::ROOT_INODE, "p1", fusefs::ROOT_INODE, "plain",
                  fusefs::RENAME_FLAG_EXCHANGE),
        ENOTDIR);
    CHECK(fs.lookup(fusefs::ROOT_INODE, "plain") == plain);
    fs.forget(plain, 1);
}

// ---- Cycle prevention, including ancestor/descendant EXCHANGE ------------

void test_rename_cycle_detection() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t a = fs.mkdir(fusefs::ROOT_INODE, "a");
    const uint64_t b = fs.mkdir(a, "b");
    const uint64_t c = fs.mkdir(b, "c");
    fs.create_file(c, "leaf");

    // Moving a directory into itself / its descendant subtree.
    CHECK_ERRNO(fs.rename(a, "b", b, "b", 0), EINVAL);
    CHECK_ERRNO(fs.rename(a, "b", c, "b", 0), EINVAL);
    CHECK_ERRNO(fs.rename(fusefs::ROOT_INODE, "a", c, "a", 0), EINVAL);

    // Ancestor/descendant EXCHANGE in either ordering must be blocked.
    CHECK_ERRNO(fs.rename(a, "b", b, "c", fusefs::RENAME_FLAG_EXCHANGE), EINVAL);
    CHECK_ERRNO(fs.rename(b, "c", a, "b", fusefs::RENAME_FLAG_EXCHANGE), EINVAL);
    CHECK_ERRNO(fs.rename(fusefs::ROOT_INODE, "a", b, "c",
                          fusefs::RENAME_FLAG_EXCHANGE),
                EINVAL);

    // Zero-damage guarantee: the tree still looks exactly as before.
    CHECK(fs.stat(b).parent == a);
    CHECK(fs.stat(c).parent == b);
    CHECK(fs.readdir(a).size() == 1U);
    CHECK(fs.readdir(b).size() == 1U);
    CHECK(fs.readdir(c).size() == 1U);

    // A legal sibling move still works.
    const uint64_t d = fs.mkdir(fusefs::ROOT_INODE, "d");
    fs.rename(a, "b", d, "b", 0);
    CHECK(fs.stat(b).parent == d);
    CHECK(fs.stat(a).nlink == 2);
    CHECK(fs.stat(d).nlink == 3);
}

// ---- rmdir emptiness and nlink conservation ------------------------------

void test_rmdir_and_nlink_conservation() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t d = fs.mkdir(fusefs::ROOT_INODE, "d");
    const uint64_t sub = fs.mkdir(d, "sub");
    fs.create_file(d, "file");

    CHECK_ERRNO(fs.rmdir(fusefs::ROOT_INODE, "d"), ENOTEMPTY);
    CHECK_ERRNO(fs.rmdir(d, "file"), ENOTDIR);
    CHECK(fs.stat(fusefs::ROOT_INODE).nlink == 3);  // root + d + sub? no: root's children dirs

    fs.forget(sub, 1);
    fs.rmdir(d, "sub");
    CHECK(!fs.exists(sub));
    CHECK(fs.stat(d).nlink == 2);
    CHECK(fs.stat(fusefs::ROOT_INODE).nlink == 3);

    const uint64_t f = fs.lookup(d, "file");
    fs.unlink(d, "file");
    CHECK(fs.stat(f).nlink == 0);
    CHECK(fs.exists(f));
    fs.forget(f, 1);
    CHECK(fs.exists(f));  // The CREATE reference still pins the inode.
    fs.forget(f, 1);
    CHECK(!fs.exists(f));

    fs.forget(d, 1);
    fs.rmdir(fusefs::ROOT_INODE, "d");
    CHECK(!fs.exists(d));
    CHECK(fs.stat(fusefs::ROOT_INODE).nlink == 2);

    // Every nlink value matches the structural definition:
    //   dir nlink == 2 + number of child directories
    //   non-dir nlink == number of dentries pointing at it
    const uint64_t x = fs.mkdir(fusefs::ROOT_INODE, "x");
    fs.mkdir(x, "x1");
    fs.mkdir(x, "x2");
    const uint64_t h = fs.create_file(fusefs::ROOT_INODE, "h");
    fs.link(fusefs::ROOT_INODE, "h2", h);
    fs.symlink(fusefs::ROOT_INODE, "s", "h2");
    CHECK(fs.stat(x).nlink == 4);
    CHECK(fs.stat(h).nlink == 2);
    CHECK(fs.stat(fusefs::ROOT_INODE).nlink == 3);

    // Remove one link: nlink drops but the inode stays alive.
    fs.unlink(fusefs::ROOT_INODE, "h2");
    CHECK(fs.stat(h).nlink == 1);
    CHECK(fs.exists(h));
}

// ---- Symlinks and hard links ---------------------------------------------

void test_symlink_and_hardlink() {
    std::vector<ReclaimEvent> events;
    fusefs::VfsCore fs = make_core(events);

    const uint64_t s = fs.symlink(fusefs::ROOT_INODE, "s", "/tmp/target");
    CHECK(fs.stat(s).type == fusefs::FileType::Symlink);
    CHECK(fs.readlink(s) == "/tmp/target");

    const uint64_t f = fs.create_file(fusefs::ROOT_INODE, "f");
    const uint64_t f2 = fs.link(fusefs::ROOT_INODE, "f2", f);
    CHECK(f2 == f);
    CHECK(fs.stat(f).nlink == 2);
    CHECK(fs.stat(f).lookup_cnt == 2);  // create + link references

    const uint64_t d = fs.mkdir(fusefs::ROOT_INODE, "d");
    CHECK_ERRNO(fs.link(fusefs::ROOT_INODE, "d2", d), EPERM);
    CHECK_ERRNO(fs.create_file(fusefs::ROOT_INODE, "f"), EEXIST);
    CHECK_ERRNO(fs.mkdir(f, "nope"), ENOTDIR);
    CHECK_ERRNO(fs.lookup(fusefs::ROOT_INODE, "nope"), ENOENT);
    CHECK_ERRNO(fs.unlink(fusefs::ROOT_INODE, "d"), EISDIR);
}

}  // namespace

int main() {
    test_lifecycle_counts();
    test_orphan_delayed_reclaim();
    test_orphan_reclaim_via_release();
    test_batch_forget();
    test_rename_default();
    test_rename_noreplace();
    test_rename_exchange();
    test_rename_cycle_detection();
    test_rmdir_and_nlink_conservation();
    test_symlink_and_hardlink();

    std::printf("checks=%d failures=%d\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
