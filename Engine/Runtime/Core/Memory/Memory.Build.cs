// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class MemoryModule : ModuleRules
{
    public MemoryModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
