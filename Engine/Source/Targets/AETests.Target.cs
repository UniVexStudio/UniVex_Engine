// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AETestsTarget : TargetRules
{
    public AETestsTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Test;
        OutputName = "AETests";

        ExtraModuleNames.AddRange(new string[] {
            "CoreTests"
        });
    }
}
