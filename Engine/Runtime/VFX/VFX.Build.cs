// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class VFXModule : ModuleRules
{
    public VFXModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Math",
            "Asset"
        });
    }
}
