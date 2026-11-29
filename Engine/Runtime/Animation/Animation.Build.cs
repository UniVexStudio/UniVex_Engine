// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class AnimationModule : ModuleRules
{
    public AnimationModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Math",
        });

        PrivateDependencyModuleNames.AddRange(new string[] {
            "Utilities",
        });
    }
}
