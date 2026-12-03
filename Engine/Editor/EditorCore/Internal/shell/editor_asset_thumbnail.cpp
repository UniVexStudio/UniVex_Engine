// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#include "editor_asset_thumbnail.h"
#include "prism/Frames.h"

#include "editor.h"

#include "prism/Application.h"
#include "prism/AssetBrowser.h"
#include "prism/Canvas.h"
#include "prism/Theme.h"

#include "gl_system_headers.h"

#include <algorithm>
#include <system_error>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace AE::Editor {
namespace {

constexpr float kLarge = 240.0F;

/// The large look at a slot's preview: the picture and the asset's name.
class LargePreview final : public prism::Widget {
public:
    LargePreview(std::vector<std::uint32_t> pixels, const int width, const int height, std::string name)
        : m_pixels(std::move(pixels)), m_width(width), m_height(height), m_name(std::move(name)) {}
    prism::Vec2 measure(prism::Vec2) override { return m_desired = constrain(prism::Vec2(kLarge + 12.0F, kLarge + 34.0F)); }
    void paint(prism::Canvas& c) override {
        const prism::Theme& t = prism::theme();
        const prism::Rect r = rect();
        c.fillRoundRect(r, 5.0F, t.panel);
        c.strokeRoundRect(r, 5.0F, t.borderStrong, 1);
        const prism::Rect image{r.x + 6.0F, r.y + 6.0F, kLarge, kLarge};
        prism::drawThumbnailBackdrop(c, image);
        c.blitBlend(m_pixels.data(), m_width, m_height, m_width, image);
        c.textIn(*t.small, prism::Rect{r.x + 8.0F, image.bottom() + 4.0F, r.w - 16.0F, 20.0F}, m_name, t.textBright,
                 prism::HAlign::Left, true);
    }
    bool onMouseDown(const prism::MouseEvent&) override {
        prism::Application::get().closePopup(this);
        return true;
    }

private:
    std::vector<std::uint32_t> m_pixels;
    int m_width = 0;
    int m_height = 0;
    std::string m_name;
};

[[nodiscard]] std::filesystem::path ResolveContentRelativePath(const std::filesystem::path& path,
                                                                  const std::filesystem::path& contentRoot) {
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    if (!contentRoot.empty()) {
        std::filesystem::path relative = std::filesystem::relative(path, contentRoot, error);
        if (!error && !relative.empty() && relative != "." && *relative.begin() != "..") {
            return relative.lexically_normal();
        }
        error.clear();
        const std::filesystem::path canonicalPath = std::filesystem::weakly_canonical(path, error);
        if (!error) {
            const std::filesystem::path canonicalRoot = std::filesystem::weakly_canonical(contentRoot, error);
            if (!error) {
                relative = std::filesystem::relative(canonicalPath, canonicalRoot, error);
                if (!error && !relative.empty() && relative != "." && *relative.begin() != "..") {
                    return relative.lexically_normal();
                }
            }
        }
    }
    if (!path.is_absolute()) {
        error.clear();
        if (!contentRoot.empty() && std::filesystem::is_regular_file(contentRoot / path, error)) {
            return path.lexically_normal();
        }
        error.clear();
        if (std::filesystem::is_regular_file(path, error)) {
            const std::filesystem::path canonical = std::filesystem::weakly_canonical(path, error);
            return error ? path.lexically_normal() : canonical;
        }
        return path.lexically_normal();
    }
    error.clear();
    return std::filesystem::is_regular_file(path, error) ? path.lexically_normal() : std::filesystem::path{};
}

} // namespace

bool ReadTexturePixels(const std::uintptr_t texture, const bool bottomUp, int& width, int& height,
                          std::vector<std::uint32_t>& pixels) {
    if (texture == 0U) {
        return false;
    }
    GLint previous = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(texture));
    GLint w = 0;
    GLint h = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
        return false;
    }
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U);
    GLint previousPack = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &previousPack);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
#if defined(__ANDROID__)
    // OpenGL ES has no glGetTexImage: read the level through a temporary framebuffer instead.
    GLint previousFramebuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    GLuint framebuffer = 0U;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, static_cast<GLuint>(texture), 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
    glDeleteFramebuffers(1, &framebuffer);
#else
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
#endif
    glPixelStorei(GL_PACK_ALIGNMENT, previousPack);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
    width = w;
    height = h;
    pixels.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int y = 0; y < h; ++y) {
        const int sy = bottomUp ? (h - 1 - y) : y;
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p =
                rgba.data() + (static_cast<std::size_t>(sy) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4U;
            pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] =
                (static_cast<std::uint32_t>(p[3]) << 24U) | (static_cast<std::uint32_t>(p[0]) << 16U) |
                (static_cast<std::uint32_t>(p[1]) << 8U) | static_cast<std::uint32_t>(p[2]);
        }
    }
    return true;
}

AssetThumbnail::AssetThumbnail(Editor& editor, const Kind kind, const float side)
    : m_editor(editor), m_kind(kind), m_side(std::clamp(side, 32.0F, 256.0F)) {
    setTooltip("Click to see it large");
}

void AssetThumbnail::setAsset(const std::filesystem::path& absolute) {
    const std::filesystem::path root = m_editor.m_services->GetProjectFileIndex().GetSnapshot().contentRoot;
    const std::filesystem::path relative = ResolveContentRelativePath(absolute, root);
    const bool has = !relative.empty();
    if (relative != m_relative || has != m_hasAsset) {
        m_relative = relative;
        m_hasAsset = has;
        m_texture = 0U;
        m_generation = 0U;
        m_pixels.clear();
        invalidate();
    }
    refresh();
}

void AssetThumbnail::refresh() {
    if (!m_hasAsset) {
        return;
    }
    std::uintptr_t texture = 0U;
    std::uint64_t generation = 0U;
    switch (m_kind) {
        case Kind::Material:
            texture = m_editor.GetMaterialThumbnail(m_relative);
            generation = m_editor.m_materialThumbnailGeneration;
            break;
        case Kind::Mesh:
            texture = m_editor.GetMeshThumbnail(m_relative);
            generation = m_editor.m_meshThumbnailGeneration;
            break;
        case Kind::Texture:
            texture = m_editor.GetTextureThumbnail(m_relative);
            generation = m_editor.m_textureThumbnailGeneration;
            break;
    }
    if (texture == 0U || (texture == m_texture && generation == m_generation && !m_pixels.empty())) {
        return;
    }
    // A material preview is a render target (bottom-up); a texture is an uploaded image, and the
    // mesh preview is drawn upright already (its projection is flipped for top-down images).
    if (ReadTexturePixels(texture, m_kind == Kind::Material, m_width, m_height, m_pixels)) {
        m_texture = texture;
        m_generation = generation;
        invalidate();
    }
}

prism::Vec2 AssetThumbnail::measure(prism::Vec2) {
    return m_desired = constrain(prism::Vec2(m_side, m_side));
}

void AssetThumbnail::paint(prism::Canvas& c) {
    // Texture thumbnails finish asynchronously. Poll the cache while the retained tile is painted
    // so the decoded image is picked up without rebuilding the Asset Table widget tree.
    if (m_kind == Kind::Texture) {
        refresh();
    }
    const prism::Theme& t = prism::theme();
    const float side = std::min(rect().w, rect().h);
    const prism::Rect r{rect().x, rect().y, side, side};
    if (m_hasAsset && !m_pixels.empty()) {
        prism::drawThumbnailBackdrop(c, r);
        c.blitBlend(m_pixels.data(), m_width, m_height, m_width, r);
    } else {
        c.fillRoundRect(r, t.radius, t.field);
        c.textIn(*t.small, r, m_hasAsset ? "..." : "Empty", t.textDim, prism::HAlign::Center, true);
    }
    // The picture's frame: the soft panel outline, brighter while the pointer is on it (it can be clicked to be seen
    // larger), with the corners rounded over the picture.
    prism::drawFrame(c, r, t.radiusPanel, prism::frameOutline(t, hovered() ? prism::FrameState::Active : prism::FrameState::Rest),
                     t.panel, false);
}

bool AssetThumbnail::onMouseDown(const prism::MouseEvent& e) {
    if (e.button != prism::MouseButton::Left || m_pixels.empty() || !prism::Application::exists()) {
        return e.button == prism::MouseButton::Left;
    }
    // Large, in a popup beside the slot, the slot itself unchanged; a click anywhere closes it.
    auto large = prism::make<LargePreview>(m_pixels, m_width, m_height, m_relative.filename().string());
    prism::PopupOptions options{};
    options.placement = prism::PopupPlacement::Below;
    options.anchor = rect();
    prism::Application::get().showPopup(large, options);
    return true;
}

} // namespace AE::Editor
