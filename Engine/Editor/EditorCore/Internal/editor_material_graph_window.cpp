// Copyright (c) 2026 Westward Studio. All Rights Reserved.
// The Material Graph Editor's entry: a request the shell's window takes on its next frame (the window,
// shell/material/editor_material_graph_editor, owns the open document).
#include "editor.h"

#include <filesystem>
#include <system_error>

namespace AE::Editor {

bool Editor::OpenMaterialGraphEditor(const std::filesystem::path& path) {
    std::error_code error;
    if (path.empty() || path.extension() != ".aematgraph" || !std::filesystem::is_regular_file(path, error)) {
        m_contentStatusMessage = "There is no material graph at " + path.string() + ".";
        return false;
    }
    m_materialGraphOpenRequest = path;
    return true;
}

} // namespace AE::Editor
