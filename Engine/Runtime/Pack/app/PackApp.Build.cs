// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class PackAppModule : ModuleRules
{
    public PackAppModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Pack"
        });

        ExcludedFiles.AddRange(new string[] {
            "asset_workload.cpp"
        });
    }
}
