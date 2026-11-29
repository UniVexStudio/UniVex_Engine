// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AEEditorTarget : TargetRules
{
    public AEEditorTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Editor;
        OutputName = "ae_editor";
        IsGuiApp = true;

        ExtraModuleNames.AddRange(new string[] {
            "EditorApp"
        });
    }
}
