// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class StringsModule : ModuleRules
{
    public StringsModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {

        });

        PrivateDependencyModuleNames.AddRange(new string[] {
            "Logging",
        });
    }
}
