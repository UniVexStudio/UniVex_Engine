// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class PhysicsModule : ModuleRules
{
    public PhysicsModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Math",
            "Scene",
            "Threading",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
