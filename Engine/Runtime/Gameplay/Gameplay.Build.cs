// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class GameplayModule : ModuleRules
{
    public GameplayModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Input",
            "Math",
            "Component",
            "Physics",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
