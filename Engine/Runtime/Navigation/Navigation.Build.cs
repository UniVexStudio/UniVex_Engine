// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class NavigationModule : ModuleRules
{
    public NavigationModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Math",
            "Scene",
            "Physics",
            "Objects3D"
        });
    }
}
