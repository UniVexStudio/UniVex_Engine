// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class RetargetModule : ModuleRules
{
    public RetargetModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Math",
            "Asset",
        });

        ExcludedFiles.AddRange(new string[] {
            "make_humanoid_reference.cpp"
        });
    }
}
