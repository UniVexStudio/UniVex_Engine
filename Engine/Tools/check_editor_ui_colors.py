#!/usr/bin/env python3
# Copyright (c) 2026 Westward Studio. All Rights Reserved.
"""Keeps the editor's windows looking like one family: no new raw colour literals in the editor shell.

A window made of PRISM parts takes its colours from the theme (`prism::theme()`, `ThemeColor(&Theme::x)`), so the
Light theme and JSON themes restyle it. A literal `prism::Color(r, g, b)` does not follow the theme. Drawing
that is data rather than chrome (gizmo axes, timelines, graphs, thumbnails) still has literals; this check
freezes how many each file has (BASELINE) so the number can only go down. A file that is not listed may have none.

    python3 Engine/Tools/check_editor_ui_colors.py [repo_root]

Lower a number here when you remove literals; never raise one or add a file: use a theme token instead
(add one to prism::Theme when none fits).
"""

import re
import sys
from pathlib import Path

SHELL = "Engine/Editor/EditorCore/Internal/shell"
LITERAL = re.compile(r"prism::Color\(|prism::Color\{|\bColor\(\s*[0-9]")

BASELINE = {
    "Engine/Editor/EditorCore/Internal/shell/anim_graph/editor_anim_graph_panel.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/anim_graph/editor_blend_space_view.cpp": 20,
    "Engine/Editor/EditorCore/Internal/shell/anim_graph/editor_state_machine_view.cpp": 16,
    "Engine/Editor/EditorCore/Internal/shell/anim_library/editor_animation_library_editor.cpp": 5,
    "Engine/Editor/EditorCore/Internal/shell/editor_asset_table.cpp": 20,
    "Engine/Editor/EditorCore/Internal/shell/editor_chrome.cpp": 2,
    "Engine/Editor/EditorCore/Internal/shell/editor_details.cpp": 5,
    "Engine/Editor/EditorCore/Internal/shell/editor_details_material.cpp": 5,
    "Engine/Editor/EditorCore/Internal/shell/editor_dock_panels.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/editor_file_dialog.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/editor_host.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/editor_icons.cpp": 2,
    "Engine/Editor/EditorCore/Internal/shell/editor_key_capture.h": 1,
    "Engine/Editor/EditorCore/Internal/shell/editor_keyframe_view.cpp": 7,
    "Engine/Editor/EditorCore/Internal/shell/editor_loading_screen.cpp": 5,
    "Engine/Editor/EditorCore/Internal/shell/editor_settings_window.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/editor_timeline_draw.cpp": 13,
    "Engine/Editor/EditorCore/Internal/shell/editor_view_toolbar.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/editor_viewport_gizmos.cpp": 29,
    "Engine/Editor/EditorCore/Internal/shell/entity/editor_entity_editor.cpp": 3,
    "Engine/Editor/EditorCore/Internal/shell/montage/editor_montage_timeline.cpp": 17,
    "Engine/Editor/EditorCore/Internal/shell/retarget/editor_retarget_diagram.cpp": 12,
    "Engine/Editor/EditorCore/Internal/shell/retarget/editor_retarget_editor.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/vfx/editor_vfx_editor.cpp": 1,
    "Engine/Editor/EditorCore/Internal/shell/widget/editor_widget_designer.cpp": 45,
    "Engine/Editor/EditorCore/Internal/shell/widget/editor_widget_palette.cpp": 3,
}


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]
    problems = []
    seen = set()
    for path in sorted((root / SHELL).rglob("*")):
        if path.suffix not in (".cpp", ".h"):
            continue
        key = path.relative_to(root).as_posix()
        count = len(LITERAL.findall(path.read_text(errors="ignore")))
        seen.add(key)
        allowed = BASELINE.get(key, 0)
        if count > allowed:
            problems.append(f"{key}: {count} raw colour literals, {allowed} allowed - use a theme colour (ThemeColor(&prism::Theme::...))")
        elif count < allowed:
            problems.append(f"{key}: now {count}, baseline says {allowed} - lower the baseline in this script")
    for key in BASELINE:
        if key not in seen:
            problems.append(f"{key}: listed in the baseline but not found - remove it")
    if problems:
        print("\n".join(problems))
        return 1
    print(f"editor ui colour check passed ({sum(BASELINE.values())} literals left in {len(BASELINE)} files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
