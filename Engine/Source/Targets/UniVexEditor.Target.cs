// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

using AEBuildTool;

public class AEEditorTarget : TargetRules
{
    public AEEditorTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Editor;
        OutputName = "uve_editor";
        IsGuiApp = true;

        ExtraModuleNames.AddRange(new string[] {
            "EditorApp"
        });
    }
}
