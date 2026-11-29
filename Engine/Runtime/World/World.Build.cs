// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class WorldModule : ModuleRules
{
    public WorldModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Scene",
            "Entity",
            "Memory",
            "Events",
            "Logging",
            "ObjectsCore",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {
            "Scheduling",
        });
    }
}
