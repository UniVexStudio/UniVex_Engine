// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class RHIModule : ModuleRules
{
    public RHIModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Math",
            "Logging",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
