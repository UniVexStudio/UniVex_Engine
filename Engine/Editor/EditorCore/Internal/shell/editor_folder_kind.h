// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <span>
#include <string>
#include <string_view>

namespace AE::Editor {

/// What a folder is for, as far as its name or what it holds says: the Content Browser draws a small emblem on the
/// folder for each kind, so a folder of blueprints or of source code reads as that at a glance.
enum class FolderKind {
    Plain,
    Blueprints,
    Widgets,
    Code,
    Textures,
    Materials,
    Models,
    Animation,
    Audio,
    Levels,
    Effects,
    Shaders,
    Fonts,
    Plugins,
};

/// The kind a folder's name says ("Blueprints", "BP", "C++", "Source", "UI", "Textures" ... any case, ignoring spaces,
/// dashes, underscores and a trailing "s" difference), or Plain.
[[nodiscard]] FolderKind FolderKindForName(std::string_view name) noexcept;

/// The kind a file extension (with its dot, any case) belongs to, or Plain when it is of no kind.
[[nodiscard]] FolderKind FolderKindForExtension(std::string_view extension) noexcept;

/// The kind most of a folder's files are, given their extensions: a kind needs at least `minShare` of the files that
/// have a kind (and at least one), else Plain. Files of no kind are not counted against it.
[[nodiscard]] FolderKind FolderKindForContents(std::span<const std::string> extensions, float minShare = 0.6F) noexcept;

/// The kind to show: what the name says if it says anything, otherwise what the folder holds.
[[nodiscard]] FolderKind ResolveFolderKind(std::string_view name, std::span<const std::string> extensions) noexcept;

/// What the line under the folder's name says: "Folder" for a plain one, "Blueprint", "Code", "Texture" ... for the rest, short enough for a small tile.
/// (The glyph on the folder is the engine's own icon for that kind of asset; the Content Browser picks it.)
[[nodiscard]] std::string_view FolderKindLabel(FolderKind kind) noexcept;

} // namespace AE::Editor
