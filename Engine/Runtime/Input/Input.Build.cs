// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class InputModule : ModuleRules
{
    public InputModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Math",
            "Events",
        });

        ExcludedFiles.AddRange(new string[] {
            "desktop:android_motion_event.cpp"
        });
    }
}
