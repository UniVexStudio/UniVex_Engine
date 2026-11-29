// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include <gtest/gtest.h>

#include "editor_square_thumbnail.h"
#include "prism/Canvas.h"

namespace AE::Editor {
namespace {

constexpr std::uint32_t kRed = 0xFFFF0000U;
constexpr std::uint32_t kGreen = 0xFF00FF00U;
constexpr std::uint32_t kBlue = 0xFF0000FFU;

ImageArgb Stripes(const int width, const int height, const bool horizontalBands, const int bandSize) {
    ImageArgb image;
    image.width = width;
    image.height = height;
    image.pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const int along = horizontalBands ? x : y;
            const int band = (along / bandSize) % 3;
            image.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)] =
                band == 0 ? kGreen : (band == 1 ? kRed : kBlue);
        }
    }
    return image;
}

std::uint32_t At(const ImageArgb& image, const int x, const int y) {
    return image.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)];
}

TEST(SquareThumbnailTest, TheResultIsExactlySquareWhateverTheSource) {
    for (const auto& [w, h] : std::vector<std::pair<int, int>>{{1, 1}, {7, 300}, {300, 7}, {64, 64}, {2000, 1500}, {33, 91}}) {
        const ImageArgb source = Stripes(w, h, true, 5);
        for (const int size : {1, 16, 72, 144}) {
            const ImageArgb out = MakeSquareThumbnail(source, size, 0.0F);
            ASSERT_TRUE(out.Valid()) << w << "x" << h << " -> " << size;
            EXPECT_EQ(out.width, size);
            EXPECT_EQ(out.height, size);
        }
    }
}

TEST(SquareThumbnailTest, AWidePictureIsCroppedAtTheCentreNotStretched) {
    // 300 x 100: green, then red, then blue, each 100 wide. The centred square is all red.
    const ImageArgb wide = Stripes(300, 100, true, 100);
    const ImageArgb out = MakeSquareThumbnail(wide, 50, 0.0F);
    for (const int x : {0, 10, 25, 40, 49}) {
        EXPECT_EQ(At(out, x, 25), kRed) << "x " << x << ": stretching would show green and blue at the sides";
    }
}

TEST(SquareThumbnailTest, ATallPictureIsCroppedAtTheCentreToo) {
    const ImageArgb tall = Stripes(100, 300, false, 100);
    const ImageArgb out = MakeSquareThumbnail(tall, 50, 0.0F);
    for (const int y : {0, 10, 25, 40, 49}) {
        EXPECT_EQ(At(out, 25, y), kRed);
    }
}

TEST(SquareThumbnailTest, ShrinkingAveragesInsteadOfSkippingPixels) {
    // A one-pixel checkerboard of black and white shrunk 8x is grey, not black or white.
    ImageArgb checker;
    checker.width = checker.height = 64;
    checker.pixels.resize(64U * 64U);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            checker.pixels[static_cast<std::size_t>(y) * 64U + static_cast<std::size_t>(x)] = ((x + y) % 2 == 0) ? 0xFFFFFFFFU : 0xFF000000U;
        }
    }
    const ImageArgb out = MakeSquareThumbnail(checker, 8, 0.0F);
    for (const std::uint32_t pixel : out.pixels) {
        const std::uint32_t grey = pixel & 0xFFU;
        EXPECT_NEAR(static_cast<double>(grey), 127.5, 2.0);
        EXPECT_EQ(pixel >> 24U, 0xFFU);
    }
}

TEST(SquareThumbnailTest, EnlargingASmallPictureIsSmoothAndKeepsItsColours) {
    ImageArgb tiny;
    tiny.width = tiny.height = 2;
    tiny.pixels = {kRed, kGreen, kBlue, 0xFFFFFFFFU};
    const ImageArgb out = MakeSquareThumbnail(tiny, 32, 0.0F);
    ASSERT_TRUE(out.Valid());
    EXPECT_EQ(At(out, 0, 0), kRed) << "the corner is the pixel's own colour";
    EXPECT_EQ(At(out, 31, 0), kGreen);
    EXPECT_EQ(At(out, 0, 31), kBlue);
    // Between red and green there is a blend, not a hard edge.
    const std::uint32_t middle = At(out, 16, 0);
    EXPECT_NE(middle, kRed);
    EXPECT_NE(middle, kGreen);
}

TEST(SquareThumbnailTest, RoundedCornersAreTransparentAndTheMiddleIsNot) {
    const ImageArgb source = Stripes(64, 64, true, 64);
    const ImageArgb out = MakeSquareThumbnail(source, 72, 10.0F);
    EXPECT_EQ(At(out, 0, 0) >> 24U, 0U);
    EXPECT_EQ(At(out, 71, 0) >> 24U, 0U);
    EXPECT_EQ(At(out, 0, 71) >> 24U, 0U);
    EXPECT_EQ(At(out, 71, 71) >> 24U, 0U);
    EXPECT_EQ(At(out, 36, 36) >> 24U, 0xFFU);
    EXPECT_EQ(At(out, 36, 0) >> 24U, 0xFFU) << "the middle of an edge is inside";
    // The rim is antialiased: somewhere along the corner the alpha is partial.
    bool partial = false;
    for (int y = 0; y < 12; ++y) {
        for (int x = 0; x < 12; ++x) {
            const std::uint32_t a = At(out, x, y) >> 24U;
            partial = partial || (a > 0U && a < 255U);
        }
    }
    EXPECT_TRUE(partial);
    const ImageArgb square = MakeSquareThumbnail(source, 72, 0.0F);
    EXPECT_EQ(At(square, 0, 0) >> 24U, 0xFFU) << "no radius: square corners";
    EXPECT_EQ(At(MakeSquareThumbnail(source, 72, 500.0F), 36, 36) >> 24U, 0xFFU) << "a huge radius is clamped to a circle";
}

TEST(SquareThumbnailTest, TransparencyIsKeptAndDoesNotBleedItsHiddenColour) {
    ImageArgb half;
    half.width = half.height = 4;
    half.pixels.assign(16U, 0U);
    // Left half opaque red, right half fully transparent but with a green colour hidden in it.
    for (int y = 0; y < 4; ++y) {
        half.pixels[static_cast<std::size_t>(y) * 4U + 0U] = kRed;
        half.pixels[static_cast<std::size_t>(y) * 4U + 1U] = kRed;
        half.pixels[static_cast<std::size_t>(y) * 4U + 2U] = 0x0000FF00U;
        half.pixels[static_cast<std::size_t>(y) * 4U + 3U] = 0x0000FF00U;
    }
    const ImageArgb out = MakeSquareThumbnail(half, 2, 0.0F);
    EXPECT_EQ(At(out, 0, 0), kRed);
    EXPECT_EQ(At(out, 1, 0) >> 24U, 0U);
    // One result pixel across the boundary: a red with half the alpha, not a muddy mix with the hidden green.
    const ImageArgb one = MakeSquareThumbnail(half, 1, 0.0F);
    EXPECT_EQ((one.pixels[0] >> 16U) & 0xFFU, 255U);
    EXPECT_EQ((one.pixels[0] >> 8U) & 0xFFU, 0U);
    EXPECT_NEAR(static_cast<double>(one.pixels[0] >> 24U), 128.0, 2.0);
}

TEST(SquareThumbnailTest, AnOutlineIsOneRingJustInsideTheEdgeAndLeavesTheRestAlone) {
    const ImageArgb source = Stripes(64, 64, true, 64);   // all green
    constexpr std::uint32_t kOutline = 0xFF404040U;
    const ImageArgb plain = MakeSquareThumbnail(source, 72, 8.0F, 0U);
    const ImageArgb ringed = MakeSquareThumbnail(source, 72, 8.0F, kOutline);
    ASSERT_TRUE(ringed.Valid());
    EXPECT_EQ(ringed.width, 72);
    EXPECT_EQ(ringed.height, 72);
    // On the straight edges the outermost pixel is the outline, the next one in is the picture again.
    EXPECT_EQ(At(ringed, 36, 0), kOutline);
    EXPECT_EQ(At(ringed, 0, 36), kOutline);
    EXPECT_EQ(At(ringed, 71, 36), kOutline);
    EXPECT_EQ(At(ringed, 36, 71), kOutline);
    EXPECT_EQ(At(ringed, 36, 1), At(plain, 36, 1));
    EXPECT_EQ(At(ringed, 36, 36), At(plain, 36, 36)) << "the middle is the picture";
    // The rounded corner stays transparent outside and the ring follows the arc: still no opaque pixel in the very corner.
    EXPECT_EQ(At(ringed, 0, 0) >> 24U, 0U);
    // No picture pixel was moved or resized: every pixel two or more in from the edge is the same with and without it.
    for (int y = 3; y < 69; ++y) {
        for (int x = 3; x < 69; ++x) {
            const bool nearCorner = (x < 12 || x > 59) && (y < 12 || y > 59);
            if (!nearCorner) {
                EXPECT_EQ(At(ringed, x, y), At(plain, x, y)) << x << "," << y;
            }
        }
    }
}

TEST(SquareThumbnailTest, ATranslucentOutlineBlendsWithThePictureAndNoOutlineChangesNothing) {
    const ImageArgb source = Stripes(64, 64, true, 64);
    const ImageArgb faint = MakeSquareThumbnail(source, 40, 0.0F, 0x80FFFFFFU);
    const std::uint32_t edge = At(faint, 20, 0);
    EXPECT_EQ(edge >> 24U, 0xFFU) << "over an opaque picture the pixel stays opaque";
    EXPECT_GT((edge >> 16U) & 0xFFU, 100U) << "red rose toward white";
    EXPECT_LT((edge >> 16U) & 0xFFU, 160U);
    const ImageArgb a = MakeSquareThumbnail(source, 40, 5.0F);
    const ImageArgb b = MakeSquareThumbnail(source, 40, 5.0F, 0U);
    EXPECT_EQ(a.pixels, b.pixels);
}

TEST(SquareThumbnailTest, NothingComesOutOfNothing) {
    EXPECT_FALSE(MakeSquareThumbnail(ImageArgb{}, 32, 0.0F).Valid());
    EXPECT_FALSE(MakeSquareThumbnail(Stripes(8, 8, true, 2), 0, 0.0F).Valid());
    EXPECT_FALSE(MakeSquareThumbnail(Stripes(8, 8, true, 2), -4, 0.0F).Valid());
    ImageArgb broken;
    broken.width = 4;
    broken.height = 4;   // no pixels
    EXPECT_FALSE(MakeSquareThumbnail(broken, 8, 0.0F).Valid());
}

class ImageFileTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = std::filesystem::temp_directory_path() / "ae_image_file_tests";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }
    void TearDown() override { std::filesystem::remove_all(root); }
    std::filesystem::path root;
};

TEST_F(ImageFileTest, APngFileIsReadBackAsItsPixels) {
    std::vector<std::uint32_t> pixels{0xFFFF0000U, 0xFF00FF00U, 0xFF0000FFU, 0x80FFFFFFU, 0xFF102030U, 0xFFAABBCCU};
    const std::filesystem::path file = root / "three_by_two.png";
    ASSERT_TRUE(prism::Canvas::writePng(file.string(), pixels.data(), 3, 2, 3));
    const std::optional<ImageArgb> loaded = LoadImageFileArgb(file);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->width, 3);
    EXPECT_EQ(loaded->height, 2);
    ASSERT_TRUE(loaded->Valid());
    EXPECT_EQ(loaded->pixels[0], 0xFFFF0000U);
    EXPECT_EQ(loaded->pixels[2], 0xFF0000FFU);
    EXPECT_EQ(loaded->pixels[4], 0xFF102030U);
}

TEST_F(ImageFileTest, MissingEmptyHugeAndNotAPictureAreRefused) {
    EXPECT_FALSE(LoadImageFileArgb(root / "nope.png").has_value());
    std::ofstream(root / "empty.png").close();
    EXPECT_FALSE(LoadImageFileArgb(root / "empty.png").has_value());
    std::ofstream(root / "text.png") << "this is not a PNG";
    EXPECT_FALSE(LoadImageFileArgb(root / "text.png").has_value());
    std::ofstream(root / "notes.txt") << "x";
    EXPECT_FALSE(LoadImageFileArgb(root / "notes.txt").has_value()) << "only by a picture extension";
    std::vector<std::uint32_t> pixels(4U, 0xFF000000U);
    ASSERT_TRUE(prism::Canvas::writePng((root / "big.png").string(), pixels.data(), 2, 2, 2));
    EXPECT_FALSE(LoadImageFileArgb(root / "big.png", 10U).has_value()) << "over the byte limit";
    EXPECT_FALSE(LoadImageFileArgb(root / "big.png", 1U << 20U, 1).has_value()) << "a side over the limit";
    EXPECT_TRUE(LoadImageFileArgb(root / "big.png").has_value());
}

} // namespace
} // namespace AE::Editor
