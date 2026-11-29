// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AEPrismTestsTarget : TargetRules
{
    public AEPrismTestsTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "ae_prism_tests";

        ExtraModuleNames.AddRange(new string[] {
            "PrismTests"
        });
    }
}
