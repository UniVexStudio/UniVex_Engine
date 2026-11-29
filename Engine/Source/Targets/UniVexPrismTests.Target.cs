// Copyright (c) 2026 UniVex Studios. All Rights Reserved.

using AEBuildTool;

public class AEPrismTestsTarget : TargetRules
{
    public AEPrismTestsTarget(TargetInfo Target) : base(Target)
    {
        Type = TargetType.Program;
        OutputName = "uve_prism_tests";

        ExtraModuleNames.AddRange(new string[] {
            "PrismTests"
        });
    }
}
