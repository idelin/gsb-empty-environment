#include "test_helpers.hpp"

using namespace cramfs_guard;
using namespace cramfs_test;

TEST(default_image_symlinks_all_stay_inside_root) {
    BuiltImage image = buildDefaultImage();
    Report report = validateImage(image.bytes);
    assertPasses(report);
    CHECK_EQ(report.stats.symlinks, 4ULL);
    CHECK(!report.has(IssueCode::SymlinkEscape));
    CHECK(!report.has(IssueCode::SymlinkTargetTruncated));
}

TEST(relative_symlink_climbing_above_root_is_intercepted) {
    BuiltImage image =
        ImageBuilder().setTree(makeEscapeTree("../../../../etc/passwd")).build();

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::SymlinkEscape);
    CHECK_EQ(issue->severity, Severity::Error);
    CHECK_EQ(issue->path, "/evil/link");
    CHECK(issue->message.find("escapes the image root") != std::string::npos);
    CHECK(!report.acceptable(false));
}

TEST(absolute_symlink_with_parent_climb_is_intercepted) {
    BuiltImage image =
        ImageBuilder().setTree(makeEscapeTree("/../../etc/shadow")).build();

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::SymlinkEscape);
    CHECK(!report.acceptable(false));
}

TEST(absolute_target_inside_image_root_is_allowed) {
    Node root;
    root.name = "/";
    root.type = Node::Type::Directory;

    Node absoluteLink;
    absoluteLink.name = "abs";
    absoluteLink.type = Node::Type::Symlink;
    absoluteLink.target = "/etc/passwd";

    Node bin;
    bin.name = "bin";
    bin.type = Node::Type::Directory;
    Node relativeLink;
    relativeLink.name = "rel";
    relativeLink.type = Node::Type::Symlink;
    relativeLink.target = "../etc/passwd";  // from /bin -> /etc/passwd
    bin.children = {relativeLink};

    root.children = {absoluteLink, bin};
    BuiltImage image = ImageBuilder().setTree(std::move(root)).build();

    Report report = validateImage(image.bytes);
    assertPasses(report);
    CHECK_EQ(report.stats.symlinks, 2ULL);
}

TEST(symlink_target_region_out_of_bounds_is_reported) {
    BuiltImage image = buildDefaultImage();
    // /evil/ok targets 13 bytes near the end; inflate its size field.
    ImageBuilder::setInodeSize(image.bytes, image.inodeOffset.at("/evil/ok"),
                                4096);

    Report report = validateImage(image.bytes);
    requireIssue(report, IssueCode::SymlinkTargetTruncated);
    CHECK(!report.acceptable(false));
}

TEST(empty_symlink_target_is_warning) {
    BuiltImage image =
        ImageBuilder().setTree(makeEscapeTree("")).build();

    Report report = validateImage(image.bytes);
    const Issue* issue = requireIssue(report, IssueCode::SymlinkTargetInvalid);
    CHECK_EQ(issue->severity, Severity::Warning);
}
