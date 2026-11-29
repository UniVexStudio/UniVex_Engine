// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

using AEBuildTool;

public class AERuntimeTarget : TargetRules
{
    public AERuntimeTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Game;
        OutputName = "uve_runtime";
        IsGuiApp = true;

        ExtraModuleNames.AddRange(new string[] {
            "EngineApp"
        });
    }
}
