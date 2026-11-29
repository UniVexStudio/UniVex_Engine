// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class EngineAppModule : ModuleRules
{
    public EngineAppModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Engine",
            "Pack"
        });

        ExcludedFiles.AddRange(new string[] {
            "editor/",
            "Android/"
        });
    }
}
