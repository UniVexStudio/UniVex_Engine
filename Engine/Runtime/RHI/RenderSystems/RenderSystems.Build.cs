// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class RenderSystemsModule : ModuleRules
{
    public RenderSystemsModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Diagnostics",
            "Containers",
            "Math",
            "Scene",
            "Asset",
            "RHI",
            "RHIShader",
            "UI",
            "Prism",
            "ObjectsCore",
            "VFX"
        });
    }
}
