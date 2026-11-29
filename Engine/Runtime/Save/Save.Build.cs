// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class SaveModule : ModuleRules
{
    public SaveModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Scene",
            "Asset"
        });

        PrivateDependencyModuleNames.AddRange(new string[] {
            "Utilities"
        });
    }
}
