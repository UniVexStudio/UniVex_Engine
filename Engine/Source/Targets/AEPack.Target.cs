// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AEPackTarget : TargetRules
{
    public AEPackTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "ae_pack";

        ExtraModuleNames.AddRange(new string[] {
            "PackApp"
        });
    }
}
