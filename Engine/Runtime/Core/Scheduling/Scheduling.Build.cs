// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class SchedulingModule : ModuleRules
{
    public SchedulingModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Containers",
            "Threading",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {
            "Utilities",
        });
    }
}
