// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace AE::Asset {
struct MaterialAsset;
}

namespace AE::Editor {

/// One decoded 8-bit RGBA image a material preview samples from. The editor decodes a material's
/// texture references itself (`.aetex` assets, plus the raw PNG/JPEG/BMP/TGA sources the material
/// picker also accepts) and hands the bytes to the renderer, so this module never touches the
/// asset database or a file path.
struct MaterialThumbnailImage final {
    std::vector<std::uint8_t> rgba8;
    int width = 0;
    int height = 0;
    /// Whether the bytes are display-encoded (sRGB) rather than linear. Albedo and emissive maps
    /// are sRGB; normal, metallic-roughness and occlusion maps are linear data. A `.aetex` asset's
    /// own colour space decides; only raw source images fall back to the caller's hint.
    bool srgb = true;

    [[nodiscard]] bool IsValid() const noexcept {
        if (width <= 0 || height <= 0) {
            return false;
        }
        const std::size_t expected =
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
        return rgba8.size() == expected;
    }
};

/// The shape the preview draws the material on.
enum class MaterialPreviewShape : std::uint8_t { Sphere = 0, Box = 1, Plane = 2 };

/// One named value of a material graph for the preview (a Float or a Color/Vector: the first three numbers).
struct MaterialThumbnailGraphValue final {
    std::string uniform;
    bool isFloat = true;
    std::array<float, 4> value{};
};

/// The decoded texture set for one material. An invalid (default) image means that slot has no
/// texture and the material's flat value applies, exactly like `kInvalidAssetGuid` in the asset.
struct MaterialThumbnailTextures final {
    MaterialThumbnailImage albedo;
    MaterialThumbnailImage normal;
    MaterialThumbnailImage metallicRoughness;
    MaterialThumbnailImage ao;
    MaterialThumbnailImage emissive;
};

/// Renders a Asset Table preview of a material: a fixed preview sphere drawn with the
/// material's own albedo, normal, metallic-roughness, occlusion and emissive inputs through a
/// physically based (GGX/Cook-Torrance) shader, under a three-light studio rig plus a hemisphere
/// ambient that stands in for an environment probe (so metals show reflections instead of
/// turning black). The result is tone mapped and display-encoded, matching how the runtime
/// encodes its own output - a mid-grey surface previews as mid-grey, not as a washed-out blob.
///
/// Why this is not MeshThumbnailRenderer: that class deliberately renders geometry only,
/// with flat single-light Lambert shading and no material, because a mesh asset's own material
/// associations are a runtime concern. A material preview needs the opposite - one fixed shape
/// and full material fidelity - so the two share only the engine's GL loader contract
/// (ae/rhi_opengl/gl_functions_ae.h) and the same GL state save/restore discipline, not code.
/// The sphere, shader, studio rig and render target are fixed; only the material inputs change.
///
/// Fidelity notes: the preview honours albedo (colour, texture, UV scale/offset), metallic,
/// roughness, the packed metallic-roughness map, tangent-space normal mapping (scale, green
/// flip), occlusion strength, emissive (colour, energy, texture), unshaded, alpha cutoff and
/// straight-alpha transparency. It deliberately does not model render-pipeline concerns that a
/// single isolated surface cannot show - shadows, screen-space effects, custom shader code,
/// parallax, clearcoat, rim or subsurface terms, and per-pass blend modes beyond straight alpha.
///
/// Not thread-safe: must be driven from the same thread that owns the editor's GL context, and
/// only after that context has been made current (matching EditorUiAssets::Initialize()'s
/// contract).
class MaterialThumbnailRenderer final {
public:
    MaterialThumbnailRenderer();
    MaterialThumbnailRenderer(const MaterialThumbnailRenderer&) = delete;
    MaterialThumbnailRenderer& operator=(const MaterialThumbnailRenderer&) = delete;
    MaterialThumbnailRenderer(MaterialThumbnailRenderer&&) = delete;
    MaterialThumbnailRenderer& operator=(MaterialThumbnailRenderer&&) = delete;
    ~MaterialThumbnailRenderer();

    /// Loads the GL function pointers this renderer needs, compiles its shader program and builds
    /// the preview sphere. A failure here (missing function pointers, shader compile/link failure)
    /// leaves the renderer permanently inert: RenderThumbnail() returns 0 for every call
    /// without touching the GPU further.
    void Initialize();

    /// Draws the preview with a material graph's surface function (`MaterialGraphCompileResult::snippet`)
    /// in place of the material's flat values and maps, until called again; an empty snippet goes back to the
    /// plain material. False (and the last good program kept) when the code does not link. The texture slots read
    /// the material's own maps, so a Texture Sample node shows only a map the material has.
    /// `maskCutoff` above 0 drops pixels whose opacity is below it (a Masked graph); `unlit` shows base colour plus emissive.
    bool SetGraphSnippet(const std::string& snippet, float maskCutoff = 0.0F, bool unlit = false);

    /// Where the preview camera looks from (yaw and pitch in radians, around the shape) and how far (1 is the default framing).
    void SetPreviewCamera(float yaw, float pitch, float zoom) noexcept;

    /// The shape the next renders draw (the sphere by default).
    void SetPreviewShape(MaterialPreviewShape shape) noexcept;

    /// The values the graph's named parameters have in the preview (what the nodes hold, or what the material sets).
    void SetGraphParameters(const std::vector<MaterialThumbnailGraphValue>& values);

    /// The seconds a graph's Time node reads (`uGraphTime`) on the next render.
    void SetGraphTime(float seconds) noexcept;

    /// Releases the shader program, the preview sphere buffers and the scratch framebuffer/
    /// depth-renderbuffer. Does not release any texture id previously returned by
    /// RenderThumbnail() - callers own those and must delete them independently (e.g. via
    /// EditorUiAssets::DeleteDynamicTexture()).
    void Shutdown() noexcept;

    /// Renders `material` on the fixed preview sphere into a new `width` x `height` RGBA8 texture,
    /// ready for direct use as a UI image id (exactly like
    /// EditorUiAssets::UploadDynamicTexture()'s return value). Returns 0 if `width`/`height`
    /// is not positive, Initialize() previously failed, or any GL step fails. The caller owns
    /// the returned texture's lifetime.
    [[nodiscard]] std::uintptr_t RenderThumbnail(const Asset::MaterialAsset& material,
                                                    const MaterialThumbnailTextures& textures, int width,
                                                    int height);

    /// Opaque - defined only in material_thumbnail_renderer_ae.cpp, which is the sole translation
    /// unit allowed to name its members. Public (rather than private) purely so that file's own
    /// free helper functions can take a `GlState&` parameter; nothing outside that .cpp can form
    /// more than a pointer/reference to this incomplete type. Keeps every GL type (function-pointer
    /// typedefs, GLuint) out of this public header, matching this codebase's established GL-header
    /// confinement discipline (see ae/rhi_opengl/gl_functions_ae.h, the shared loader contract
    /// this renderer draws through).
    struct GlState;

private:
    std::unique_ptr<GlState> m_gl;
};

} // namespace AE::Editor
