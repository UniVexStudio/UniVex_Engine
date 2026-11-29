// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class PluginsModule : ModuleRules
{
    public PluginsModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Asset",
            "Blueprint",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
