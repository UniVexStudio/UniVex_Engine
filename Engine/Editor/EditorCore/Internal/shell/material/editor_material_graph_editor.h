// Copyright (c) 2026 Westward Studio. All Rights Reserved.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>

namespace AE::Editor {

class Editor;
class EditorHost;

/// The Material Graph Editor: an open `.aematgraph` in a window of its own.
///
///   [logo] [File Edit Help | document tab | window buttons]
///   [ Save | Undo Redo | Add... | Auto Layout | Fit | compile result                    ]
///   [ node canvas                                          | Details | GLSL | Issues     ]
///
/// The canvas is the PRISM node graph, bound to the asset: moving a node, wiring a pin, deleting,
/// duplicating and the values in the nodes all change the asset (one undo step each), and the asset is
/// compiled to GLSL after every change. Nothing is written until Save, and Save writes the one file.
class EditorMaterialGraphEditor final {
public:
    EditorMaterialGraphEditor(Editor& editor, EditorHost& host);
    ~EditorMaterialGraphEditor();
    EditorMaterialGraphEditor(const EditorMaterialGraphEditor&) = delete;
    EditorMaterialGraphEditor& operator=(const EditorMaterialGraphEditor&) = delete;

    /// Once a frame: opens the window for a pending open request, keeps it up to date, renders it.
    void Frame();
    [[nodiscard]] int WindowId() const noexcept { return m_window; }
    [[nodiscard]] bool IsOpen() const noexcept;
    [[nodiscard]] bool IsDirty() const;
    bool SaveScreenshot(const std::filesystem::path& path);

private:
    struct Impl;
    struct PendingOpen;
    Editor& m_editor;
    EditorHost& m_host;
    int m_window = 0;
    std::unique_ptr<Impl> m_impl;
    std::shared_ptr<PendingOpen> m_pendingOpen;
    std::uint64_t m_loadSession = 0U;
};

} // namespace AE::Editor
