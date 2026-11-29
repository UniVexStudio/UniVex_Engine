// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "i_project_file_index.h"
#include "editor.h"

namespace AE::Editor::Tests {
namespace {

using Asset::ProjectFileEntryKind;
using Asset::ProjectFileEntry;

[[nodiscard]] std::vector<ProjectFileEntry> PickerEntries() {
    return {
        {std::filesystem::path{"Anims"}, ProjectFileEntryKind::Directory, std::nullopt},
        {std::filesystem::path{"Props"}, ProjectFileEntryKind::Directory, std::nullopt},
        {std::filesystem::path{"walk.aeanimlib"}, ProjectFileEntryKind::File, std::nullopt},
        {std::filesystem::path{"Run.aeanimlib"}, ProjectFileEntryKind::File, std::nullopt},
        {std::filesystem::path{"notes.txt"}, ProjectFileEntryKind::File, std::nullopt},
        {std::filesystem::path{"Anims/idle.aeanimlib"}, ProjectFileEntryKind::File, std::nullopt},
        {std::filesystem::path{"Anims/nested"}, ProjectFileEntryKind::Directory, std::nullopt},
    };
}

TEST(FilePickerTest, ListingSplitsFoldersAndMatchingFilesSorted) {
    const FilePickerListing listing =
        Editor::BuildFilePickerListing(PickerEntries(), {}, {".aeanimlib"}, "");
    EXPECT_EQ(listing.folders, (std::vector<std::filesystem::path>{"Anims", "Props"}));
    EXPECT_EQ(listing.files, (std::vector<std::filesystem::path>{"Run.aeanimlib", "walk.aeanimlib"}));
}

TEST(FilePickerTest, ListingDescendsAndSearchIsCaseInsensitive) {
    const std::vector<ProjectFileEntry> entries = PickerEntries();
    const FilePickerListing sub =
        Editor::BuildFilePickerListing(entries, "Anims", {".aeanimlib"}, "");
    EXPECT_EQ(sub.folders, (std::vector<std::filesystem::path>{"Anims/nested"}));
    EXPECT_EQ(sub.files, (std::vector<std::filesystem::path>{"Anims/idle.aeanimlib"}));
    const FilePickerListing found = Editor::BuildFilePickerListing(entries, {}, {".aeanimlib"}, "run");
    EXPECT_EQ(found.files, (std::vector<std::filesystem::path>{"Run.aeanimlib"}));
    // Folders never hide behind the search: navigation stays put.
    EXPECT_EQ(found.folders.size(), 2U);
    const FilePickerListing none = Editor::BuildFilePickerListing(entries, {}, {".aescene"}, "");
    EXPECT_TRUE(none.files.empty());
}

TEST(FilePickerTest, ListingMatchesAnyOfSeveralKindsOrEveryFile) {
    const std::vector<ProjectFileEntry> entries = PickerEntries();
    const FilePickerListing multi =
        Editor::BuildFilePickerListing(entries, {}, {".aeanimlib", ".txt"}, "");
    EXPECT_EQ(multi.files, (std::vector<std::filesystem::path>{"Run.aeanimlib", "notes.txt", "walk.aeanimlib"}));
    const FilePickerListing all = Editor::BuildFilePickerListing(entries, {}, {}, "");
    EXPECT_EQ(all.files.size(), 3U);
}

} // namespace
} // namespace AE::Editor::Tests
