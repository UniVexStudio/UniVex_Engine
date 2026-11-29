// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class RHINullModule : ModuleRules
{
    public RHINullModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "RHI",
            "Logging",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
