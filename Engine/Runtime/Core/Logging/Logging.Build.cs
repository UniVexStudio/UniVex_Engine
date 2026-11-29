// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class LoggingModule : ModuleRules
{
    public LoggingModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
