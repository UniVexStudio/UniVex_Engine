// Copyright (c) 2026 Westward Studio. All Rights Reserved.

using AEBuildTool;

public class EngineModule : ModuleRules
{
    public EngineModule(ReadOnlyTargetRules Target) : base(Target)
    {
        Type = ModuleType.StaticLibrary;

        PublicDependencyModuleNames.AddRange(new string[] {
            "Platform",
            "Logging",
            "Diagnostics",
            "Utilities",
            "Events",
            "Memory",
            "Threading",
            "Commandline",
            "Config",
            "Asset",
            "Scene",
            "Physics",
            "Navigation",
            "Gameplay",
            "AI",
            "Input",
            "Audio",
            "Save",
            "UI",
            "Window",
            "RHI",
            "RHIShader",
            "RHIOpenGL",
            "RHIVulkan",
            "RHINull",
            "RenderSystems",
            "Blueprint",
            "Networking",
            "VFX",
            "Plugins"
        });

        PublicDefinitions.AddRange(new string[] {
            // Windowed rendering: GLFW and desktop OpenGL, or the activity surface and OpenGL ES on Android.
            "AE_HAS_DESKTOP_GL=1"
        });
    }
}
