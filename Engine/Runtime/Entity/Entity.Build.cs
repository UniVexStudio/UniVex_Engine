// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class EntityModule : ModuleRules
{
    public EntityModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Memory",
            "Events",
            "Component",
            "Utilities",
            "Threading",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
