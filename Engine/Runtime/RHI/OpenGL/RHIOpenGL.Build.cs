// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class RHIOpenGLModule : ModuleRules
{
    public RHIOpenGLModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "RHI",
            "Window",
            "Platform",
            "Logging",
        });
    }
}
