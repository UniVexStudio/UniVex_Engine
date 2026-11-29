// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AssetWorkloadAppModule : ModuleRules
{
    public AssetWorkloadAppModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Pack",
            "Engine"
        });

        ExcludedFiles.AddRange(new string[] {
            "main.cpp"
        });
    }
}
