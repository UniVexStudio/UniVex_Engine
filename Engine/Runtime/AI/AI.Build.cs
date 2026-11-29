// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AIModule : ModuleRules
{
    public AIModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Component",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {

        });
    }
}
