// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

/// libae_editor.so: the AfterlightEngine editor for Android. The Android engine package ships it as
/// ae_editor (Engine/Tools/package_engine.py), which the Hub loads to open a project.
public class AEEditorAndroidTarget : TargetRules
{
    public AEEditorAndroidTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "ae_editor";
        ExtraModuleNames.AddRange(new string[] {
            "EditorAndroid"
        });
    }
}
