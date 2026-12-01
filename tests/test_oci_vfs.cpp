#include "oci_vfs/oci_vfs.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

template <typename Exception, typename Function>
void expect_throw(Function&& function, const std::string& message) {
    try {
        function();
        check(false, message + " (no exception)");
    } catch (const Exception&) {
    } catch (const std::exception& error) {
        check(false, message + " (wrong exception: " + error.what() + ")");
    }
}

bool has_entry_path(const oci_vfs::Layer& layer, const std::string& path) {
    for (const oci_vfs::Entry& entry : layer.entries) {
        if (entry.path == path) {
            return true;
        }
    }
    return false;
}

bool has_opaque_at(const oci_vfs::Layer& layer, const std::string& directory) {
    const std::string suffix = ".wh..wh..opq";
    const std::string expected =
        directory.empty() ? suffix : directory + "/" + suffix;
    return has_entry_path(layer, expected);
}

struct Rng {
    std::uint32_t state;

    std::uint32_t next() {
        state = state * 1664525U + 1013904223U;
        return state;
    }

    std::uint32_t pick(std::uint32_t limit) {
        return next() % limit;
    }
};

void test_sha256_vectors() {
    check(oci_vfs::sha256_hex("") ==
              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
          "SHA-256 of empty string");
    check(oci_vfs::sha256_hex("abc") ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
          "SHA-256 of abc");
    check(oci_vfs::sha256_hex(std::string(1000000U, 'a')) ==
              "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
          "SHA-256 of one million bytes");
}

void test_basic_merge_and_digest() {
    oci_vfs::Layer lower;
    lower.add_directory(".", 0755, 0, 0);
    lower.add_directory("usr", 0755, 0, 0);
    lower.add_directory("usr/bin", 0755, 0, 0);
    lower.add_file("usr/bin/tool", "one", 0755, 10, 20);

    oci_vfs::Layer upper;
    upper.add_directory("usr", 0755, 0, 0);
    upper.add_file("usr/bin/tool", "two", 0700, 11, 21);
    upper.add_file("usr/share/info", "metadata", 0640, 12, 22);

    const oci_vfs::Vfs tree =
        oci_vfs::Vfs::from_layers({lower, upper});
    const oci_vfs::Node& tool = tree.at("usr/bin/tool");
    check(tool.type == oci_vfs::EntryType::Regular, "tool is regular");
    check(tool.content == "two", "upper content wins");
    check(tool.permissions == 0700 && tool.uid == 11 && tool.gid == 21,
          "upper metadata wins");
    check(tree.at("usr").permissions == 0755, "directory metadata preserved");
    check(tree.exists("usr/share/info"), "implicit parent directory created");

    oci_vfs::Layer reordered;
    reordered.add_file("usr/share/info", "metadata", 0640, 12, 22);
    reordered.add_file("usr/bin/tool", "two", 0700, 11, 21);
    reordered.add_directory("usr/bin", 0755, 0, 0);
    reordered.add_directory("usr", 0755, 0, 0);
    const oci_vfs::Vfs other =
        oci_vfs::Vfs::from_layers({lower, reordered});
    check(tree.digest() == other.digest(),
          "tree digest is independent of entry order");
    check(tree.equivalent(other), "reordered tree is equivalent");

    oci_vfs::Layer same_records = lower;
    std::reverse(same_records.entries.begin(), same_records.entries.end());
    check(lower.digest() == same_records.digest(),
          "layer digest canonicalizes entry order");
}

void test_whiteout_and_type_replacement() {
    oci_vfs::Layer lower;
    lower.add_directory("etc", 0755, 0, 0);
    lower.add_file("etc/old", "old", 0644, 0, 0);
    lower.add_directory("tree", 0755, 0, 0);
    lower.add_directory("tree/deep", 0755, 0, 0);
    lower.add_file("tree/deep/file", "deep", 0644, 0, 0);

    oci_vfs::Layer upper;
    upper.add_whiteout("etc/old");
    upper.add_file("tree", "replacement", 0600, 3, 4);
    upper.add_file("etc/new", "new", 0644, 0, 0);

    const oci_vfs::Vfs tree = oci_vfs::Vfs::from_layers({lower, upper});
    check(!tree.exists("etc/old"), "whiteout removes file");
    check(tree.exists("etc/new"), "same-layer entry survives whiteout");
    check(!tree.exists("tree/deep"), "file replacement removes subtree");
    check(tree.at("tree").type == oci_vfs::EntryType::Regular,
          "upper file replaces lower directory");
    check(tree.at("tree").content == "replacement",
          "replacement content is retained");
}

void test_nested_opaque() {
    oci_vfs::Layer lower;
    lower.add_directory("a", 0755, 0, 0);
    lower.add_directory("a/b", 0755, 0, 0);
    lower.add_file("a/b/lower-one", "1", 0644, 0, 0);
    lower.add_file("a/b/lower-two", "2", 0644, 0, 0);
    lower.add_directory("a/b/deep", 0755, 0, 0);
    lower.add_file("a/b/deep/lower-three", "3", 0644, 0, 0);
    lower.add_file("a/outside", "keep", 0644, 0, 0);

    oci_vfs::Layer upper;
    upper.add_opaque("a/b");
    upper.add_directory("a/b", 0711, 5, 6);
    upper.add_file("a/b/upper", "u", 0600, 7, 8);
    upper.add_directory("a/b/new-deep", 0750, 9, 10);
    upper.add_file("a/b/new-deep/item", "n", 0640, 9, 10);

    const oci_vfs::Vfs tree = oci_vfs::Vfs::from_layers({lower, upper});
    check(!tree.exists("a/b/lower-one"), "opaque removes lower file one");
    check(!tree.exists("a/b/lower-two"), "opaque removes lower file two");
    check(!tree.exists("a/b/deep"), "opaque removes nested lower subtree");
    check(tree.exists("a/b/upper"), "opaque keeps same-layer file");
    check(tree.exists("a/b/new-deep/item"),
          "opaque keeps same-layer nested entry");
    check(tree.exists("a/outside"), "opaque does not affect sibling");
    check(tree.at("a/b").permissions == 0711,
          "same-layer directory metadata survives opaque marker");
}

void test_cross_layer_hardlinks() {
    oci_vfs::Layer lower;
    lower.add_file("a", "original", 0644, 1, 2);
    lower.add_hardlink("b", "a");
    lower.add_hardlink("c", "b");

    oci_vfs::Vfs tree = oci_vfs::Vfs::from_layer(lower);
    const std::uint64_t original_inode = tree.at("a").inode;
    check(tree.at("b").inode == original_inode, "b shares lower inode");
    check(tree.at("c").inode == original_inode, "c shares lower inode");
    check(tree.at("b").content_hash == tree.at("a").content_hash,
          "hardlink content hash matches");

    oci_vfs::Layer overwrite;
    overwrite.add_file("a", "replacement", 0600, 3, 4);
    tree.apply(overwrite);
    check(tree.at("a").content == "replacement", "a was replaced");
    check(tree.at("a").inode != original_inode, "replacement gets new inode");
    check(tree.at("b").content == "original",
          "b preserves old inode content");
    check(tree.at("c").content == "original",
          "c preserves transitively linked content");
    check(tree.at("b").inode == original_inode,
          "b keeps original inode after target overwrite");
    check(tree.at("b").inode == tree.at("c").inode,
          "surviving links remain a group");

    oci_vfs::Layer deletion;
    deletion.add_whiteout("a");
    tree.apply(deletion);
    check(!tree.exists("a"), "whiteout removes overwritten target");
    check(tree.at("b").content == "original",
          "whiteout of target preserves old hardlink inode");
    check(tree.at("b").inode == tree.at("c").inode,
          "hardlink group survives target whiteout");
}

void test_path_escape_rejection() {
    oci_vfs::Layer lower;
    lower.add_directory("a", 0755, 0, 0);
    lower.add_symlink("a/up", "../../outside", 0, 0);
    lower.add_symlink("bad-abs", "/../../outside", 0, 0);
    lower.add_symlink("abs", "/inside/target", 0, 0);
    lower.add_directory("inside", 0755, 0, 0);
    lower.add_directory("inside/target", 0755, 0, 0);
    lower.add_directory("real", 0755, 0, 0);
    lower.add_file("real/file", "ok", 0644, 0, 0);
    lower.add_symlink("safe", "real", 0, 0);

    oci_vfs::Vfs tree = oci_vfs::Vfs::from_layer(lower);
    expect_throw<oci_vfs::PathEscapeError>(
        [&tree]() { static_cast<void>(tree.resolve("a/up")); },
        "relative symlink escaping root is rejected");
    expect_throw<oci_vfs::PathEscapeError>(
        [&tree]() { static_cast<void>(tree.resolve("a/up/../safe")); },
        "symlink traversal cannot be hidden behind a parent component");
    expect_throw<oci_vfs::PathEscapeError>(
        [&tree]() { static_cast<void>(tree.resolve("bad-abs")); },
        "absolute symlink target cannot climb above the virtual root");
    check(tree.resolve("abs") == "inside/target",
          "absolute container symlink is rooted at the virtual root");
    check(tree.resolve("safe/file") == "real/file",
          "safe relative symlink ancestor resolves");
    check(tree.resolve("safe/../real/file") == "real/file",
          "parent components are resolved after following symlinks");

    oci_vfs::Layer attack;
    attack.add_file("a/up/pwned", "bad", 0644, 0, 0);
    expect_throw<oci_vfs::PathEscapeError>(
        [&tree, &attack]() { tree.apply(attack); },
        "entry through escaping symlink is rejected");
    expect_throw<oci_vfs::PathError>(
        [&tree]() { static_cast<void>(tree.resolve("../outside")); },
        "lexical traversal above root is rejected");
    expect_throw<oci_vfs::PathError>(
        [&tree]() { static_cast<void>(tree.resolve("a/../../outside")); },
        "multiple parent components above root are rejected");

    oci_vfs::Layer invalid;
    invalid.add_file("../entry", "bad", 0644, 0, 0);
    expect_throw<oci_vfs::PathError>(
        [&tree, &invalid]() { tree.apply(invalid); },
        "layer entry path with parent traversal is rejected");
}

void test_metadata_equivalence() {
    oci_vfs::Layer lower;
    lower.add_file("f", "content", 0644, 1, 2);
    lower.add_character_device("null", 1, 3, 0666, 0, 0);
    lower.add_block_device("disk", 8, 0, 0600, 0, 6);
    lower.add_fifo("pipe", 0640, 3, 4);
    oci_vfs::Layer changed;
    changed.add_file("f", "content", 0600, 1, 2);
    changed.add_character_device("null", 1, 5, 0666, 0, 0);
    changed.add_block_device("disk", 8, 0, 0600, 0, 6);
    changed.add_fifo("pipe", 0640, 3, 4);
    const oci_vfs::Vfs first = oci_vfs::Vfs::from_layer(lower);
    const oci_vfs::Vfs second = oci_vfs::Vfs::from_layer(changed);
    check(!first.equivalent(second), "permission difference is detected");
    check(!first.digest().empty() && first.digest() != second.digest(),
          "digest changes with metadata");
    check(first.at("null").device_major == 1 &&
              first.at("null").device_minor == 3,
          "character device numbers are retained");
    check(first.at("disk").type == oci_vfs::EntryType::BlockDevice,
          "block device type is retained");
    check(first.at("pipe").type == oci_vfs::EntryType::Fifo,
          "FIFO type is retained");
}

void test_diff_round_trip() {
    oci_vfs::Layer base_layer;
    base_layer.add_directory("etc", 0755, 0, 0);
    base_layer.add_file("etc/old-a", "a", 0644, 1, 1);
    base_layer.add_file("etc/old-b", "b", 0644, 1, 1);
    base_layer.add_file("etc/stable", "stable", 0644, 2, 2);
    base_layer.add_directory("nested", 0755, 0, 0);
    base_layer.add_directory("nested/opaque", 0755, 0, 0);
    base_layer.add_file("nested/opaque/x", "x", 0644, 0, 0);
    base_layer.add_file("nested/opaque/y", "y", 0644, 0, 0);
    base_layer.add_directory("replace", 0755, 0, 0);
    base_layer.add_file("replace/deep/file", "deep", 0644, 0, 0);
    base_layer.add_file("linked-a", "linked", 0644, 4, 5);
    base_layer.add_hardlink("linked-b", "linked-a");
    base_layer.add_file("metadata", "same", 0644, 0, 0);

    oci_vfs::Layer target_layer;
    target_layer.add_directory("etc", 0755, 0, 0);
    target_layer.add_file("etc/new-a", "na", 0600, 7, 8);
    target_layer.add_file("etc/new-b", "nb", 0640, 7, 8);
    target_layer.add_file("etc/stable", "stable", 0644, 2, 2);
    target_layer.add_directory("nested", 0755, 0, 0);
    target_layer.add_directory("nested/opaque", 0750, 3, 4);
    target_layer.add_file("nested/opaque/z", "z", 0600, 3, 4);
    target_layer.add_file("replace", "now-a-file", 0644, 0, 0);
    target_layer.add_file("linked-a", "linked-new", 0640, 9, 10);
    target_layer.add_hardlink("linked-b", "linked-a");
    target_layer.add_file("metadata", "same", 0600, 1, 1);
    target_layer.add_symlink("a-link", "etc/stable", 0, 0);

    const oci_vfs::Vfs base = oci_vfs::Vfs::from_layer(base_layer);
    const oci_vfs::Vfs target = oci_vfs::Vfs::from_layer(target_layer);
    const oci_vfs::Layer delta = oci_vfs::diff(base, target);
    check(has_opaque_at(delta, "nested/opaque"),
          "diff emits nested opaque marker for replaced contents");
    check(!has_entry_path(delta, "nested/opaque/.wh.x"),
          "opaque marker replaces per-child whiteouts");

    oci_vfs::Vfs rebuilt = base;
    rebuilt.apply(delta);
    check(rebuilt.equivalent(target),
          "diff/apply round trip is metadata-equivalent: " +
              rebuilt.first_difference(target));
    check(rebuilt.digest() == target.digest(),
          "round trip has identical canonical digest");

    const oci_vfs::Layer reverse = oci_vfs::diff(target, base);
    oci_vfs::Vfs reversed = target;
    reversed.apply(reverse);
    check(reversed.equivalent(base),
          "reverse diff/apply round trip is equivalent: " +
              reversed.first_difference(base));
}

void test_diff_minimality_and_hardlinks() {
    oci_vfs::Layer base_layer;
    base_layer.add_directory("d", 0755, 0, 0);
    base_layer.add_file("d/a", "a", 0644, 0, 0);
    base_layer.add_file("d/b", "b", 0644, 0, 0);

    oci_vfs::Layer target_layer;
    target_layer.add_directory("d", 0755, 0, 0);
    target_layer.add_file("d/c", "c", 0600, 1, 1);

    const oci_vfs::Vfs base = oci_vfs::Vfs::from_layer(base_layer);
    const oci_vfs::Vfs target = oci_vfs::Vfs::from_layer(target_layer);
    const oci_vfs::Layer delta = oci_vfs::diff(base, target);
    check(has_opaque_at(delta, "d"), "multi-removal diff uses opaque marker");
    check(!has_entry_path(delta, "d/.wh.a"),
          "opaque marker avoids redundant whiteout a");
    check(!has_entry_path(delta, "d/.wh.b"),
          "opaque marker avoids redundant whiteout b");

    oci_vfs::Layer separate;
    separate.add_file("left", "same", 0644, 0, 0);
    separate.add_file("right", "same", 0644, 0, 0);
    oci_vfs::Layer linked;
    linked.add_file("left", "same", 0644, 0, 0);
    linked.add_hardlink("right", "left");
    const oci_vfs::Vfs separate_tree = oci_vfs::Vfs::from_layer(separate);
    const oci_vfs::Vfs linked_tree = oci_vfs::Vfs::from_layer(linked);
    check(!separate_tree.equivalent(linked_tree),
          "identical content on separate inodes is not equivalent");

    const oci_vfs::Layer link_delta = oci_vfs::diff(separate_tree, linked_tree);
    check(!has_entry_path(link_delta, "left") &&
              has_entry_path(link_delta, "right"),
          "diff reuses an existing inode and adds only the new hardlink name");
    oci_vfs::Vfs link_rebuilt = separate_tree;
    link_rebuilt.apply(link_delta);
    check(link_rebuilt.equivalent(linked_tree),
          "diff restores the target hardlink group");
    check(link_rebuilt.at("left").inode == link_rebuilt.at("right").inode,
          "rebuilt hardlink inode is shared");

    const oci_vfs::Layer split_delta = oci_vfs::diff(linked_tree, separate_tree);
    oci_vfs::Vfs split_rebuilt = linked_tree;
    split_rebuilt.apply(split_delta);
    check(split_rebuilt.equivalent(separate_tree),
          "diff splits a lower hardlink group when target has separate inodes");
    check(split_rebuilt.at("left").inode != split_rebuilt.at("right").inode,
          "split hardlink inodes differ");
}

void test_diff_removes_single_path_with_whiteout() {
    oci_vfs::Layer base_layer;
    base_layer.add_file("keep", "keep", 0644, 0, 0);
    base_layer.add_file("remove", "remove", 0644, 0, 0);
    const oci_vfs::Vfs base = oci_vfs::Vfs::from_layer(base_layer);

    oci_vfs::Layer target_layer;
    target_layer.add_file("keep", "keep", 0644, 0, 0);
    const oci_vfs::Vfs target = oci_vfs::Vfs::from_layer(target_layer);
    const oci_vfs::Layer delta = oci_vfs::diff(base, target);
    check(has_entry_path(delta, ".wh.remove"),
          "single removal uses a named whiteout");

    oci_vfs::Vfs rebuilt = base;
    rebuilt.apply(delta);
    check(rebuilt.equivalent(target), "single whiteout round trip");

    const oci_vfs::Layer no_change = oci_vfs::diff(base, base);
    check(no_change.entries.empty(), "equal trees produce an empty diff");
}

void test_diff_deleted_hardlink_target() {
    oci_vfs::Layer base_layer;
    base_layer.add_file("target", "payload", 0644, 0, 0);
    base_layer.add_hardlink("survivor", "target");
    base_layer.add_hardlink("also", "target");
    const oci_vfs::Vfs base = oci_vfs::Vfs::from_layer(base_layer);

    oci_vfs::Layer target_layer;
    target_layer.add_file("survivor", "payload", 0644, 0, 0);
    target_layer.add_hardlink("also", "survivor");
    const oci_vfs::Vfs target = oci_vfs::Vfs::from_layer(target_layer);
    const oci_vfs::Layer delta = oci_vfs::diff(base, target);

    oci_vfs::Vfs rebuilt = base;
    rebuilt.apply(delta);
    check(rebuilt.equivalent(target),
          "surviving hardlinks preserve inode semantics after target deletion: " +
              rebuilt.first_difference(target));
}

void test_randomized_diff_round_trips() {
    const std::vector<std::string> directories{
        "a", "a/x", "a/y", "b", "b/x", "c", "c/deep"};
    const std::vector<std::string> files{
        "a/f0", "a/f1", "a/x/f2", "b/f3", "b/x/f4", "c/f5", "c/deep/f6",
        "top"};
    Rng rng{0x5eed1234U};

    for (int iteration = 0; iteration < 200; ++iteration) {
        const auto build = [&rng, &directories,
                            &files](std::uint32_t salt) {
            oci_vfs::Layer layer;
            for (const std::string& directory : directories) {
                const std::uint32_t mode =
                    0700U + rng.pick(0100U) + salt % 2U;
                layer.add_directory(directory, mode, rng.pick(4U),
                                    (salt + rng.pick(3U)) % 4U);
            }

            std::vector<std::string> regular_files;
            for (std::size_t index = 0; index < files.size(); ++index) {
                const std::uint32_t choice = rng.pick(5U);
                const std::string& path = files[index];
                if (choice == 0U && !regular_files.empty()) {
                    const std::string& target =
                        regular_files[rng.pick(
                            static_cast<std::uint32_t>(
                                regular_files.size()))];
                    layer.add_hardlink(path, target);
                } else if (choice == 1U) {
                    layer.add_symlink(path, "a/f0");
                } else {
                    const std::string content =
                        std::string(1U, static_cast<char>(
                                           static_cast<unsigned>('a' +
                                               rng.pick(5U))));
                    layer.add_file(path, content, 0600U + rng.pick(0100U),
                                   rng.pick(3U), rng.pick(3U));
                    regular_files.push_back(path);
                }
            }
            return oci_vfs::Vfs::from_layer(layer);
        };

        oci_vfs::Vfs base = build(0U);
        oci_vfs::Vfs target = build(1U);
        const oci_vfs::Layer delta = oci_vfs::diff(base, target);
        oci_vfs::Vfs rebuilt = base;
        rebuilt.apply(delta);
        check(rebuilt.equivalent(target),
              "randomized diff round trip " + std::to_string(iteration) +
                  ": " + rebuilt.first_difference(target));

        const oci_vfs::Layer reverse = oci_vfs::diff(target, base);
        oci_vfs::Vfs reverse_rebuilt = target;
        reverse_rebuilt.apply(reverse);
        check(reverse_rebuilt.equivalent(base),
              "randomized reverse round trip " + std::to_string(iteration) +
                  ": " + reverse_rebuilt.first_difference(base));
    }
}

}  // namespace

int main() {
    test_sha256_vectors();
    test_basic_merge_and_digest();
    test_whiteout_and_type_replacement();
    test_nested_opaque();
    test_cross_layer_hardlinks();
    test_path_escape_rejection();
    test_metadata_equivalence();
    test_diff_round_trip();
    test_diff_minimality_and_hardlinks();
    test_diff_removes_single_path_with_whiteout();
    test_diff_deleted_hardlink_target();
    test_randomized_diff_round_trips();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all tests passed\n";
    return 0;
}
