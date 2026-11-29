// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

using AEBuildTool;

public class AEPackTarget : TargetRules
{
    public AEPackTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "uve_pack";

        ExtraModuleNames.AddRange(new string[] {
            "PackApp"
        });
    }
}
