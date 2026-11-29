// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class PackModule : ModuleRules
{
    public PackModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Engine",
            "Platform",
            "Asset",
            "Scene"
        });

        ExcludedFiles.AddRange(new string[] {
            "app/"
        });
    }
}
