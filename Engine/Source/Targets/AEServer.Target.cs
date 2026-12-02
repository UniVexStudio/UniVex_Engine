// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AEServerTarget : TargetRules
{
    public AEServerTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "ae_server";

        ExtraModuleNames.AddRange(new string[] {
            "EngineApp"
        });
    }
}
