// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class ComponentModule : ModuleRules
{
    public ComponentModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Math",
            "Asset",
            "ObjectsCore",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
