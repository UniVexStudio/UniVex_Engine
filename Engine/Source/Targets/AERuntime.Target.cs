// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AERuntimeTarget : TargetRules
{
    public AERuntimeTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Game;
        OutputName = "ae_runtime";
        IsGuiApp = true;

        ExtraModuleNames.AddRange(new string[] {
            "EngineApp"
        });
    }
}
