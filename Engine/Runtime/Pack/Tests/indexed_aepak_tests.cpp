// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include "indexed_aepak.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace AE::Pack::Tests {
namespace {

TEST(IndexedAepakTest, WritesReadsAndVerifiesSha256WithRleCompression) {
    const std::filesystem::path archivePath =
        std::filesystem::temp_directory_path() / "ae_indexed_aepak_test.aepak";
    std::error_code ec;
    std::filesystem::remove(archivePath, ec);

    std::vector<std::byte> repeated(1024U, std::byte{0x41});
    std::vector<std::byte> mixed{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};

    std::vector<AepakEntryInput> inputs;
    inputs.push_back({"textures/brick.aetex", 101ULL, repeated, AepakCompression::Rle});
    inputs.push_back({"scenes/main.aescene", 202ULL, mixed, AepakCompression::None});

    std::string err;
    ASSERT_TRUE(WriteIndexedAepak(archivePath, inputs, &err)) << err;

    IndexedAepakReader reader;
    ASSERT_TRUE(reader.Open(archivePath, &err)) << err;
    EXPECT_EQ(reader.EntryCount(), 2U);

    const auto tocBrick = reader.FindByPath("textures/brick.aetex");
    ASSERT_TRUE(tocBrick.has_value());
    EXPECT_EQ(tocBrick->compression, AepakCompression::Rle);
    EXPECT_LT(tocBrick->compressedSize, tocBrick->uncompressedSize);

    std::vector<std::byte> outBrick;
    ASSERT_TRUE(reader.ReadEntry("textures/brick.aetex", outBrick, &err)) << err;
    EXPECT_EQ(outBrick, repeated);

    std::vector<std::byte> outScene;
    ASSERT_TRUE(reader.ReadEntryByGuid(202ULL, outScene, &err)) << err;
    EXPECT_EQ(outScene, mixed);

    // Corrupt a payload byte and confirm SHA-256 verification rejects it.
    {
        std::fstream corrupt(archivePath, std::ios::binary | std::ios::in | std::ios::out);
        corrupt.seekp(static_cast<std::streamoff>(tocBrick->dataOffset), std::ios::beg);
        const char bad = static_cast<char>(0x00);
        corrupt.write(&bad, 1);
    }
    EXPECT_FALSE(reader.ReadEntry("textures/brick.aetex", outBrick, &err));

    reader.Close();
    std::filesystem::remove(archivePath, ec);
}

} // namespace
} // namespace AE::Pack::Tests
