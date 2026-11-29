// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class ContainersModule : ModuleRules
{
    public ContainersModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Logging",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
